#include <TFT_eSPI.h>
#include <math.h>
#include <freertos/FreeRTOS.h>
#include <freertos/task.h>
#include <freertos/queue.h>
#include <freertos/semphr.h>
#include "tinyexpr.h"

// -----------------------
// Global Objects & Variables
// -----------------------

TFT_eSPI tft = TFT_eSPI();

int displayWidth, displayHeight;
const int inputAreaHeight = 40;  // Top area for input text

int graphXStart, graphXEnd, graphWidth, graphYStart, graphYEnd;
int kbHeight = 100;  // Height for the keyboard area
int kbY = 0;         // Y coordinate for the keyboard

// Virtual Keyboard Setup (5×5 layout)
const int kbCols = 5;
const int kbRows = 5;
int keyWidth, keyHeight;
const char* keyLabels[kbRows][kbCols] = {
  {"(",  "0",  "1",  "4",  "7"},
  {")",  ".",  "2",  "5",  "8"},
  {"sin", "x",  "3",  "6",  "9"},
  {"cos", "+",  "-",  "*",  "/"},
  {"tan", "OK", "^",  "DEL", "CLR"}
};

struct Key {
  String label;
  int x;
  int y;
  int w;
  int h;
};

Key keys[kbRows * kbCols];

// -----------------------
// Global OS Objects
// -----------------------

struct TouchEvent {
  uint16_t x;
  uint16_t y;
};

QueueHandle_t touchQueue;       
SemaphoreHandle_t plotUpdateSem;  
SemaphoreHandle_t exprMutex;      
SemaphoreHandle_t inputMutex;     
SemaphoreHandle_t graphDataMutex; 
SemaphoreHandle_t tftMutex;       

// -----------------------
// Global State Variables
// -----------------------

String inputStr = "";     
String userFunction = ""; 
te_expr *expr = NULL;     
double x_value = 0;       

// Graph data storage
#define MAX_GRAPH_POINTS 320
int graphPointsX[MAX_GRAPH_POINTS];
int graphPointsY[MAX_GRAPH_POINTS];
int numGraphPoints = 0;
bool newGraphDataReady = false;

// -----------------------
// Calibration for fallback mapping (non‑numeric keys)
// (These numbers are based on your debug output.)
// -----------------------
bool swapTouchXY = true;   
bool invertTouchY = false; 

// -----------------------
// Helper Functions
// -----------------------

float mapFloat(float x, float in_min, float in_max, float out_min, float out_max) {
  return (x - in_min) * (out_max - out_min) / (in_max - in_min) + out_min;
}

void setupVirtualKeyboard() {
  int kbWidth = displayWidth;
  keyWidth = kbWidth / kbCols;
  keyHeight = kbHeight / kbRows;
  
  int index = 0;
  for (int row = 0; row < kbRows; row++) {
    for (int col = 0; col < kbCols; col++) {
      keys[index].label = String(keyLabels[row][col]);
      keys[index].x = col * keyWidth;
      keys[index].y = kbY + row * keyHeight;
      keys[index].w = keyWidth;
      keys[index].h = keyHeight;
      index++;
    }
  }
}

String checkKeys(uint16_t touchX, uint16_t touchY) {
  for (int i = 0; i < kbRows * kbCols; i++) {
    if (touchX >= keys[i].x && touchX < (keys[i].x + keys[i].w) &&
        touchY >= keys[i].y && touchY < (keys[i].y + keys[i].h)) {
      return keys[i].label;
    }
  }
  return "";
}

// -----------------------
// Task: Touch Task
// -----------------------
void touchTask(void *pvParameters) {
  TouchEvent event;
  uint16_t tx, ty;
  while (true) {
    xSemaphoreTake(tftMutex, portMAX_DELAY);
    bool touched = tft.getTouch(&tx, &ty);
    xSemaphoreGive(tftMutex);
    
    if (touched) {
      event.x = tx;
      event.y = ty;
      xQueueSend(touchQueue, &event, portMAX_DELAY);
      while (true) {
        xSemaphoreTake(tftMutex, portMAX_DELAY);
        bool stillTouched = tft.getTouch(&tx, &ty);
        xSemaphoreGive(tftMutex);
        if (!stillTouched)
          break;
        vTaskDelay(20 / portTICK_PERIOD_MS);
      }
    }
    vTaskDelay(10 / portTICK_PERIOD_MS);
  }
}

// -----------------------
// Task: Input Task
// -----------------------
void inputTask(void *pvParameters) {
  TouchEvent event;
  while (true) {
    if (xQueueReceive(touchQueue, &event, portMAX_DELAY) == pdTRUE) {
      uint16_t rawX = event.x;
      uint16_t rawY = event.y;
      uint16_t tx = rawX;
      uint16_t ty = rawY;
      
      if (swapTouchXY) {
        uint16_t temp = tx;
        tx = ty;
        ty = temp;
      }
      if (invertTouchY) {
        ty = displayHeight - ty;
      }
      
      String keyPressed = "";
      
      // Forced Numeric Mapping for keys 1–9:
      if ((tx >= 140) && (tx <= 300) && (ty >= 160) && (ty <= 210)) {
        int numCol;
        if (tx < 184) {
          numCol = 0;
        } else if (tx < 244) {
          numCol = 1;
        } else {
          numCol = 2;
        }
        int numRow;
        if (ty < 180) {
          numRow = 0;
        } else if (ty < 195) {
          numRow = 1;
        } else {
          numRow = 2;
        }
        int keyCol = numCol + 2;
        int keyRow = numRow;
        int index = keyRow * kbCols + keyCol;
        keyPressed = keys[index].label;
      }
      else {
        uint16_t mappedX, mappedY;
        if (tx < 100) {
          // Group A (left side keys)
          mappedX = map(tx, 20, 100, 0, 2 * keyWidth);
          mappedY = map(ty, 170, 240, kbY, kbY + kbHeight);
        }
        else {
          // Group B (other non-numeric keys)
          mappedX = map(tx, 150, 280, 2 * keyWidth, displayWidth);
          if (ty < 220)
            mappedY = map(ty, 210, 220, kbY + 3 * keyHeight, kbY + 4 * keyHeight);
          else
            mappedY = map(ty, 220, 240, kbY + 4 * keyHeight, kbY + kbHeight);
        }
        keyPressed = checkKeys(mappedX, mappedY);
      }
      
      if (keyPressed != "") {
        xSemaphoreTake(inputMutex, portMAX_DELAY);
        if (keyPressed == "CLR") {
          inputStr = "";
        } else if (keyPressed == "DEL") {
          if (inputStr.length() > 0)
            inputStr.remove(inputStr.length() - 1);
        } else if (keyPressed == "OK") {
          int error;
          te_variable vars[] = {{"x", &x_value}};
          te_expr *newExpr = te_compile(inputStr.c_str(), vars, 1, &error);
          if (newExpr) {
            xSemaphoreTake(exprMutex, portMAX_DELAY);
            if (expr) te_free(expr);
            expr = newExpr;
            userFunction = inputStr;
            xSemaphoreGive(exprMutex);
            xSemaphoreGive(plotUpdateSem);
          }
          inputStr = "";
        } else {
          if (keyPressed == "sin" || keyPressed == "cos" || keyPressed == "tan")
            inputStr += keyPressed + String("(x)");
          else
            inputStr += keyPressed;
        }
        xSemaphoreGive(inputMutex);
      }
    }
  }
}

// -----------------------
// Task: Plot Task
// -----------------------
void plotTask(void *pvParameters) {
  float mathXMin = -8, mathXMax = 8;
  float mathYMin = -10, mathYMax = 10;
  
  while (true) {
    xSemaphoreTake(plotUpdateSem, portMAX_DELAY);
    
    xSemaphoreTake(exprMutex, portMAX_DELAY);
    te_expr *currentExpr = expr;
    xSemaphoreGive(exprMutex);
    
    xSemaphoreTake(graphDataMutex, portMAX_DELAY);
    numGraphPoints = 0;
    for (int pixelX = graphXStart; pixelX < graphXStart + graphWidth && numGraphPoints < MAX_GRAPH_POINTS; pixelX++) {
      float mathX = mapFloat(pixelX, graphXStart, graphXStart + graphWidth, mathXMin, mathXMax);
      x_value = mathX;
      double mathY = te_eval(currentExpr);
      int pixelY = round(mapFloat(mathY, mathYMin, mathYMax, graphYEnd, graphYStart));
      graphPointsX[numGraphPoints] = pixelX;
      graphPointsY[numGraphPoints] = pixelY;
      numGraphPoints++;
    }
    newGraphDataReady = true;
    xSemaphoreGive(graphDataMutex);
  }
}

// -----------------------
// Draw Static UI (Called Once)
// -----------------------
void drawStaticUI() {
  xSemaphoreTake(tftMutex, portMAX_DELAY);
  tft.fillScreen(TFT_BLACK);
  
  // Draw input area.
  tft.fillRect(0, 0, displayWidth, inputAreaHeight, TFT_WHITE);
  tft.drawRect(0, 0, displayWidth, inputAreaHeight, TFT_BLACK);
  
  // Draw keyboard area.
  tft.fillRect(0, kbY, displayWidth, kbHeight, TFT_LIGHTGREY);
  for (int i = 0; i < kbRows * kbCols; i++) {
    tft.drawRect(keys[i].x, keys[i].y, keys[i].w, keys[i].h, TFT_BLACK);
    tft.setTextDatum(MC_DATUM);
    tft.setTextColor(TFT_BLACK, TFT_LIGHTGREY);
    tft.drawString(keys[i].label, keys[i].x + keys[i].w / 2, keys[i].y + keys[i].h / 2);
  }
  
  // Draw graph area border.
  tft.drawRect(graphXStart, graphYStart, graphWidth, graphYEnd - graphYStart, TFT_WHITE);
  xSemaphoreGive(tftMutex);
}

// -----------------------
// Task: Dynamic Display Update Task
// -----------------------
void dynamicDisplayTask(void *pvParameters) {
  while (true) {
    xSemaphoreTake(tftMutex, portMAX_DELAY);
    
    // Update input area.
    tft.fillRect(1, 1, displayWidth - 2, inputAreaHeight - 2, TFT_WHITE);
    tft.setTextColor(TFT_BLACK, TFT_WHITE);
    tft.setTextSize(1);
    tft.setCursor(10, 10);
    xSemaphoreTake(inputMutex, portMAX_DELAY);
    tft.print("f(x) = ");
    tft.print(inputStr);
    xSemaphoreGive(inputMutex);
    
    if (newGraphDataReady) {
      // Clear inner graph area.
      tft.fillRect(graphXStart + 1, graphYStart + 1, graphWidth - 2, (graphYEnd - graphYStart) - 2, TFT_BLACK);
      
      // Set viewport (clipping) for the inner graph area.
      tft.setViewport(graphXStart + 1, graphYStart + 1, graphWidth - 2, (graphYEnd - graphYStart) - 2);
      
      // In the viewport, the coordinate system starts at (0,0)
      int vpWidth = graphWidth - 2;
      int vpHeight = (graphYEnd - graphYStart) - 2;
      // Draw axes at the center of the viewport.
      int axisX = vpWidth / 2;
      int axisY = vpHeight / 2;
      tft.drawLine(axisX, 0, axisX, vpHeight, TFT_WHITE);
      tft.drawLine(0, axisY, vpWidth, axisY, TFT_WHITE);
      
      // Draw the graph lines.
      // Convert each absolute coordinate into local viewport coordinates.
      for (int i = 1; i < numGraphPoints; i++) {
        int localX0 = graphPointsX[i - 1] - (graphXStart + 1);
        int localY0 = graphPointsY[i - 1] - (graphYStart + 1);
        int localX1 = graphPointsX[i] - (graphXStart + 1);
        int localY1 = graphPointsY[i] - (graphYStart + 1);
        tft.drawLine(localX0, localY0, localX1, localY1, TFT_GREEN);
      }
      
      tft.resetViewport();  // Reset clipping
      
      newGraphDataReady = false;
    }
    
    xSemaphoreGive(tftMutex);
    vTaskDelay(50 / portTICK_PERIOD_MS);
  }
}

// -----------------------
// Setup and Loop
// -----------------------
void setup() {
  Serial.begin(115200);
  delay(100);
  
  tft.begin();
  tft.setRotation(0); // Adjust rotation as needed
  
  displayWidth = tft.width();
  displayHeight = tft.height();
  
  // Define graph and keyboard areas.
  graphXStart = 10;
  graphXEnd = displayWidth - 10;
  graphWidth = graphXEnd - graphXStart;
  graphYStart = inputAreaHeight + 10;
  kbY = displayHeight - kbHeight;
  graphYEnd = kbY - 10;
  
  exprMutex = xSemaphoreCreateMutex();
  inputMutex = xSemaphoreCreateMutex();
  graphDataMutex = xSemaphoreCreateMutex();
  plotUpdateSem = xSemaphoreCreateBinary();
  tftMutex = xSemaphoreCreateMutex();
  
  touchQueue = xQueueCreate(10, sizeof(TouchEvent));
  
  te_variable vars[] = {{"x", &x_value}};
  expr = te_compile("0", vars, 1, NULL);
  userFunction = "0";
  inputStr = "";
  
  setupVirtualKeyboard();
  drawStaticUI();
  
  xTaskCreate(touchTask, "TouchTask", 4096, NULL, 3, NULL);
  xTaskCreate(inputTask, "InputTask", 4096, NULL, 2, NULL);
  xTaskCreate(plotTask, "PlotTask", 4096, NULL, 2, NULL);
  xTaskCreate(dynamicDisplayTask, "DisplayTask", 4096, NULL, 3, NULL);
}

void loop() {
  vTaskDelete(NULL);
}