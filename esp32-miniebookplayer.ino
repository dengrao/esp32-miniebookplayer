/**
 * espOS - ESP32 Micro Operating System
 * Features: SPI OLED, SD File System, BT Sync, BT Streamer, Calculator, Native BLE Macro Pad
 * Library Required: "ESP32-A2DP" by Phil Schatzmann, "HijelHID_BLEKeyboard" by Hijel
 */
 // Change BT speaker name in code to stream music to speaker

#include <SPI.h>
#include <Adafruit_GFX.h>
#include <Adafruit_SSD1306.h>
#include <Keypad.h>
#include "FS.h"
#include "SD.h"
#include "BluetoothSerial.h"
#include "BluetoothA2DPSource.h" 
#include <HijelHID_BLEKeyboard.h>

// --- Hardware Definitions ---
#define SPI_SCK     18
#define SPI_MISO    19
#define SPI_MOSI    23
#define OLED_CS     22
#define OLED_DC      2
#define OLED_RESET   4
#define SD_CS        5
#define BATTERY_PIN 34  
#define SCREEN_WIDTH 128 
#define SCREEN_HEIGHT 64 

// --- Constants & Math ---
const float R1 = 100100.0; 
const float R2 = 47500.0;  
const float VOLTAGE_DIVIDER_RATIO = (R1 + R2) / R2;

// --- Keypad Configuration ---
const byte ROWS = 4; 
const byte COLS = 4; 
char keys[ROWS][COLS] = {
  { 1,  2,  3,  4},
  { 5,  6,  7,  8},
  { 9, 10, 11, 12},
  {13, 14, 15, 16}
};
byte rowPins[ROWS] = {27, 14, 12, 13}; 
byte colPins[COLS] = {26, 25, 33, 32}; 

// Global Key Mappings
#define KEY_POWER       1   
#define KEY_BRIGHT_UP   2
#define KEY_BRIGHT_DOWN 3
#define KEY_UP         10
#define KEY_RIGHT       7
#define KEY_SELECT     11
#define KEY_DOWN       12
#define KEY_BACK       15  

// --- Global Objects ---
Adafruit_SSD1306 display(SCREEN_WIDTH, SCREEN_HEIGHT, &SPI, OLED_DC, OLED_RESET, OLED_CS);
Keypad keypad = Keypad(makeKeymap(keys), rowPins, colPins, ROWS, COLS);
BluetoothSerial SerialBT;
BluetoothA2DPSource a2dp_source;
HijelHID_BLEKeyboard bleKeyboard("espOS_Remote", "espOS", 100);

// --- System State ---
enum ScreenState {
  SCREEN_MENU,
  SCREEN_FILES,
  SCREEN_BLUETOOTH,
  SCREEN_BT_STREAM,
  SCREEN_CALC,
  SCREEN_MACRO,
  SCREEN_FILE_VIEWER
};

ScreenState currentScreen = SCREEN_MENU;
int selectedAppIndex = 0;
const int NUM_APPS = 6;
String appNames[NUM_APPS] = {"Files", "BT Sync", "BT Streamer", "Calculator", "Macro Pad", "Restart"};

// File Handling
#define MAX_FILES 10
String fileNames[MAX_FILES];
int numFiles = 0;
int selectedFileIndex = 0;
String openFilePath = "";
long fileOffset = 0;
long currentFileSize = 0;
const int BYTES_PER_PAGE = 168;

// Hardware State
bool displayIsOn = true;
int displayContrast = 128;
bool isBTActive = false;
File btFile;
File audioFile;
long btBytesReceived = 0;

enum BTState { BT_WAITING_FOR_NAME, BT_RECEIVING_DATA };
BTState currentBTState = BT_WAITING_FOR_NAME;
String incomingFileName = "";
unsigned long lastDisplayUpdate = 0;

// --- Calculator Variables ---
String calcDisplay = "0";
float calcVal1 = 0;
char calcOp = ' ';
bool calcNewInput = true;

// --- BT Streamer Variables ---
enum BTStreamState {
  STREAM_SELECT_FILE,
  STREAM_SCANNING,
  STREAM_SELECT_DEVICE,
  STREAM_PLAYING
};
BTStreamState streamState = STREAM_SELECT_FILE;

#define MAX_BT_DEVICES 5
String discoveredDevices[MAX_BT_DEVICES];
int numDiscoveredDevices = 0;
int selectedDeviceIndex = 0;
int playingFileIndex = 0; 

bool isA2DPActive = false;
bool isStreamPaused = false;
volatile bool trackFinished = false; 
int a2dpVolume = 60; 
const long SECONDS_5_BYTES = 882000; 

// --- Macro Variables ---
bool isMacroActive = false;

void drawUI(); // Forward declaration

// --- Battery Logic ---
int getFilteredBattery() {
  uint32_t adc_mV = analogReadMilliVolts(BATTERY_PIN);
  float pinVoltage = adc_mV / 1000.0;
  float batteryVoltage = pinVoltage * VOLTAGE_DIVIDER_RATIO;
  int rawPct = map(batteryVoltage * 100, 600, 840, 0, 100);
  return constrain(rawPct, 0, 100);
}

// --- Progress System Logic ---
String getProgressPath(String originalPath) {
  if (!SD.exists("/sys")) SD.mkdir("/sys");
  String nameOnly = originalPath;
  if (nameOnly.startsWith("/")) nameOnly = nameOnly.substring(1);
  return "/sys/" + nameOnly + ".pos";
}

void saveFileProgress(String path, long offset) {
  String progPath = getProgressPath(path);
  File f = SD.open(progPath, FILE_WRITE);
  if (f) { f.print(offset); f.close(); }
}

long loadFileProgress(String path) {
  String progPath = getProgressPath(path);
  if (!SD.exists(progPath)) return 0;
  File f = SD.open(progPath, FILE_READ);
  if (f) {
    String val = f.readString();
    f.close();
    return (long)val.toInt();
  }
  return 0;
}

// --- Audio Streamer Logic ---
int32_t get_audio_data(Frame *data, int32_t len) {
  if (isStreamPaused || !audioFile) {
    memset(data, 0, len * sizeof(Frame));
    return len; 
  }
  
  int bytesToRead = len * sizeof(Frame);
  int bytesRead = audioFile.read((uint8_t*)data, bytesToRead);
  
  if (bytesRead < bytesToRead) {
    memset(((uint8_t*)data) + bytesRead, 0, bytesToRead - bytesRead);
    trackFinished = true; 
  }
  return len; 
}

void switchTrack(int direction) {
  if (numFiles <= 0) return;
  
  if (audioFile) {
      if (direction == 0 && trackFinished) {
          saveFileProgress("/" + fileNames[playingFileIndex], 44);
      } else {
          saveFileProgress("/" + fileNames[playingFileIndex], audioFile.position());
      }
      audioFile.close();
  }
  
  if (direction > 0) { // Next
      playingFileIndex = (playingFileIndex + 1) % numFiles;
  } else if (direction < 0) { // Prev
      playingFileIndex = (playingFileIndex + numFiles - 1) % numFiles;
  } else { // Auto Next
      playingFileIndex = (playingFileIndex + 1) % numFiles;
  }
  
  selectedFileIndex = playingFileIndex; // Keep UI cursor synced
  
  audioFile = SD.open("/" + fileNames[playingFileIndex]);
  if (audioFile) {
      long historyOffset = loadFileProgress("/" + fileNames[playingFileIndex]);
      if (historyOffset >= 44 && historyOffset < audioFile.size()) {
          audioFile.seek(historyOffset);
      } else {
          audioFile.seek(44); 
      }
      isStreamPaused = false;
      trackFinished = false;
  }
  if (currentScreen == SCREEN_BT_STREAM) drawUI();
}

// --- Calculator App Logic ---
void handleCalculatorInput(int key) {
  if (key >= 1 && key <= 10) {
    int digit = (key == 10) ? 0 : key;
    if (calcNewInput) { calcDisplay = String(digit); calcNewInput = false; }
    else {
      if (calcDisplay == "0") calcDisplay = String(digit);
      else if (calcDisplay.length() < 12) calcDisplay += String(digit);
    }
  }
  else if (key >= 11 && key <= 14) {
    calcVal1 = calcDisplay.toFloat();
    calcOp = (key == 11) ? '+' : (key == 12) ? '-' : (key == 13) ? '/' : '*';
    calcNewInput = true;
  }
  else if (key == 16) {
    float calcVal2 = calcDisplay.toFloat();
    float result = 0;
    if (calcOp == '+') result = calcVal1 + calcVal2;
    else if (calcOp == '-') result = calcVal1 - calcVal2;
    else if (calcOp == '*') result = calcVal1 * calcVal2;
    else if (calcOp == '/') result = (calcVal2 != 0) ? calcVal1 / calcVal2 : 0;
    calcDisplay = String(result);
    if (calcDisplay.endsWith(".00")) calcDisplay = calcDisplay.substring(0, calcDisplay.length() - 3);
    calcNewInput = true;
  }
}

// --- Setup ---
void setup() {
  Serial.begin(115200);
  pinMode(OLED_CS, OUTPUT); digitalWrite(OLED_CS, HIGH);
  pinMode(SD_CS, OUTPUT); digitalWrite(SD_CS, HIGH);
  SPI.begin(SPI_SCK, SPI_MISO, SPI_MOSI);
  
  if(!display.begin(SSD1306_SWITCHCAPVCC)) while(true);

  display.clearDisplay();
  display.setTextColor(SSD1306_WHITE);
  display.println(F("espOS Booting..."));
  display.display();

  if(SD.begin(SD_CS, SPI)) {
    if (!SD.exists("/sys")) SD.mkdir("/sys");
  }
  
  analogSetPinAttenuation(BATTERY_PIN, ADC_11db);
  drawUI();
}

// --- UI Rendering ---
void drawUI() {
  if (!displayIsOn) return;
  display.clearDisplay();
  
  if (currentScreen != SCREEN_FILE_VIEWER) {
    display.setTextSize(1);
    display.setCursor(0, 0);
    display.print(F("espOS")); 
    display.setCursor(65, 0);
    display.printf("BAT:%d%%", getFilteredBattery());
    display.drawLine(0, 10, SCREEN_WIDTH, 10, SSD1306_WHITE);
  }

  switch(currentScreen) {
    case SCREEN_MENU:
      display.setCursor(0, 15); display.println(F("Main Menu:"));
      for(int i = 0; i < 4; i++) {
        int idx = i + (selectedAppIndex > 3 ? selectedAppIndex - 3 : 0);
        if (idx >= NUM_APPS) break;
        int y = 26 + (i * 10);
        if(idx == selectedAppIndex) {
          display.fillRect(0, y-1, SCREEN_WIDTH, 9, SSD1306_WHITE);
          display.setTextColor(SSD1306_BLACK);
        } else display.setTextColor(SSD1306_WHITE);
        display.setCursor(5, y); display.println(appNames[idx]);
      }
      break;
    case SCREEN_FILES:
      display.setCursor(0, 12); display.println(F("SD Card:"));
      for(int i = 0; i < 4; i++) {
        int idx = i + (selectedFileIndex > 3 ? selectedFileIndex - 3 : 0);
        if (idx >= numFiles) break;
        int y = 22 + (i * 10);
        if (idx == selectedFileIndex) { display.fillRect(0, y-1, SCREEN_WIDTH, 9, SSD1306_WHITE); display.setTextColor(SSD1306_BLACK); }
        display.setCursor(5, y); display.println(fileNames[idx].substring(0, 20));
        display.setTextColor(SSD1306_WHITE);
      }
      break;
    case SCREEN_BT_STREAM:
      if (streamState == STREAM_SELECT_FILE) {
        display.setCursor(0, 15); display.println(F("Select .wav:"));
        if (numFiles == 0) { display.setCursor(10, 35); display.println(F("No .wav files")); }
        for(int i = 0; i < 3; i++) {
          int idx = i + (selectedFileIndex > 2 ? selectedFileIndex - 2 : 0);
          if (idx >= numFiles) break;
          int y = 26 + (i * 10);
          if (idx == selectedFileIndex) { display.fillRect(0, y-1, SCREEN_WIDTH, 9, SSD1306_WHITE); display.setTextColor(SSD1306_BLACK); }
          display.setCursor(5, y); display.println(fileNames[idx].substring(0, 18));
          display.setTextColor(SSD1306_WHITE);
        }
      } 
      else if (streamState == STREAM_SCANNING) {
        display.setCursor(0, 15); display.println(F("BT Scanner"));
        display.setCursor(10, 35); display.println(F("Scanning for"));
        display.setCursor(10, 45); display.println(F("devices (5s)..."));
      } 
      else if (streamState == STREAM_SELECT_DEVICE) {
        display.setCursor(0, 15); display.println(F("Select Speaker:"));
        if (numDiscoveredDevices == 0) { display.setCursor(10, 35); display.println(F("No devices found.")); }
        for(int i = 0; i < 3; i++) {
          int idx = i + (selectedDeviceIndex > 2 ? selectedDeviceIndex - 2 : 0);
          if (idx >= numDiscoveredDevices) break;
          int y = 26 + (i * 10);
          if (idx == selectedDeviceIndex) { display.fillRect(0, y-1, SCREEN_WIDTH, 9, SSD1306_WHITE); display.setTextColor(SSD1306_BLACK); }
          display.setCursor(5, y); display.println(discoveredDevices[idx].substring(0, 18));
          display.setTextColor(SSD1306_WHITE);
        }
      }
      else if (streamState == STREAM_PLAYING) {
        display.setCursor(0, 15); display.print(F("File: ")); display.println(fileNames[playingFileIndex].substring(0, 15));
        display.setCursor(0, 25); display.print(F("To: ")); display.println(discoveredDevices[selectedDeviceIndex].substring(0, 16));
        display.setCursor(0, 35); display.print(isStreamPaused ? F("Status: PAUSED") : F("Status: PLAYING"));
        display.setCursor(0, 45); display.printf("Vol:%d S16:P/P", a2dpVolume);
        display.setCursor(0, 55); display.print(F("^v:Trk  S7/11:Seek"));
      }
      break;
    case SCREEN_CALC:
      display.setCursor(0, 15); display.println(F("Calculator:"));
      display.drawRect(0, 28, 128, 22, SSD1306_WHITE);
      display.setTextSize(2); display.setCursor(5, 32); display.println(calcDisplay);
      display.setTextSize(1); display.setCursor(0, 54); display.print(F("S11-14:+ - / * S16:="));
      break;
    case SCREEN_MACRO:
      display.setCursor(0, 15); display.println(F("Macro Pad:"));
      display.setCursor(0, 25);
      if (bleKeyboard.isPaired()) {
        display.println(F("Status: CONNECTED"));
        display.setCursor(0, 40); display.print(F("S16:Play/Pause S12:Mute"));
        display.setCursor(0, 50); display.print(F("S2/S3:Vol  S7/11:Skip"));
      } else {
        display.println(F("Status: Pairing..."));
        display.setCursor(0, 35); display.print(F("Pair Phone/PC to:"));
        display.setCursor(0, 45); display.print(F("'espOS_Remote'"));
      }
      break;
    case SCREEN_FILE_VIEWER:
      {
        File file = SD.open(openFilePath);
        if (file) {
          currentFileSize = file.size();
          file.seek(fileOffset);
          char buffer[BYTES_PER_PAGE + 1];
          int bytesRead = file.readBytes(buffer, BYTES_PER_PAGE);
          buffer[bytesRead] = '\0'; 
          file.close();
          display.setCursor(0, 0); display.print(buffer);
        }
      }
      break;
    case SCREEN_BLUETOOTH:
      display.setCursor(0, 15); display.println(F("Bluetooth Sync"));
      display.setCursor(0, 30);
      if (!SerialBT.hasClient()) {
        display.println(F("Status: Waiting..."));
        display.setCursor(0, 45); display.println(F("Send .txt or .wav"));
      } else {
        display.println(F("Status: Linked"));
        display.setCursor(0, 45); display.print(F("File: ")); display.println(incomingFileName.substring(0, 12));
        display.setCursor(0, 55); display.printf("Rx: %ld bytes", btBytesReceived);
      }
      break;
  }
  display.display();
  display.setTextColor(SSD1306_WHITE);
}

void loadFiles(String ext = "") {
  numFiles = 0;
  File root = SD.open("/");
  while (File entry = root.openNextFile()) {
    String n = String(entry.name());
    if (n != "sys" && numFiles < MAX_FILES) {
      String extUpper = ext;
      extUpper.toUpperCase();
      if (ext == "" || n.endsWith(ext) || n.endsWith(extUpper)) fileNames[numFiles++] = n;
    }
    entry.close();
  }
  root.close();
}

void loop() {
  char key = keypad.getKey();
  if (key) {
    int cmd = (int)key;
    
    // --- Global Display Power Control ---
    if (cmd == KEY_POWER) {
      displayIsOn = !displayIsOn;
      display.ssd1306_command(displayIsOn ? SSD1306_DISPLAYON : SSD1306_DISPLAYOFF);
      return;
    }

    // --- Global Volume & Brightness Multiplexer ---
    if (currentScreen == SCREEN_MACRO && bleKeyboard.isPaired()) {
      if (cmd == KEY_BRIGHT_UP) { bleKeyboard.tap(MEDIA_VOLUME_UP); drawUI(); return; }
      if (cmd == KEY_BRIGHT_DOWN) { bleKeyboard.tap(MEDIA_VOLUME_DOWN); drawUI(); return; }
    } else if (isA2DPActive) {
      if (cmd == KEY_BRIGHT_UP) { 
        a2dpVolume = min(127, a2dpVolume + 10);
        a2dp_source.set_volume(a2dpVolume);
        if (currentScreen == SCREEN_BT_STREAM) drawUI();
        return;
      }
      if (cmd == KEY_BRIGHT_DOWN) { 
        a2dpVolume = max(0, a2dpVolume - 10);
        a2dp_source.set_volume(a2dpVolume);
        if (currentScreen == SCREEN_BT_STREAM) drawUI();
        return;
      }
    } else {
      if (cmd == KEY_BRIGHT_UP) {
        displayContrast = min(255, displayContrast + 32);
        display.ssd1306_command(SSD1306_SETCONTRAST);
        display.ssd1306_command(displayContrast);
        return;
      }
      if (cmd == KEY_BRIGHT_DOWN) {
        displayContrast = max(0, displayContrast - 32);
        display.ssd1306_command(SSD1306_SETCONTRAST);
        display.ssd1306_command(displayContrast);
        return;
      }
    }

    // --- Navigation Logic ---
    if (cmd == KEY_BACK) { 
      if (currentScreen == SCREEN_BLUETOOTH) { SerialBT.end(); isBTActive = false; currentScreen = SCREEN_MENU; drawUI(); return; }
      if (currentScreen == SCREEN_FILE_VIEWER) { saveFileProgress(openFilePath, fileOffset); currentScreen = SCREEN_FILES; drawUI(); return; }
      if (currentScreen == SCREEN_MACRO) { currentScreen = SCREEN_MENU; drawUI(); return; }
      
      // Handle back button for BT Streamer
      if (currentScreen == SCREEN_BT_STREAM) { 
        if (streamState == STREAM_PLAYING) {
           if (audioFile) saveFileProgress("/" + fileNames[playingFileIndex], audioFile.position());
           streamState = STREAM_SELECT_FILE; // Go back to track select, KEEP playing music!
           drawUI();
           return;
        } else if (streamState == STREAM_SELECT_DEVICE) {
           streamState = STREAM_SELECT_FILE;
           drawUI();
           return;
        } else {
           currentScreen = SCREEN_MENU;
           drawUI();
           return;
        }
      }
      
      currentScreen = SCREEN_MENU;
      drawUI();
      return;
    }

    if (currentScreen == SCREEN_MENU) {
      if (cmd == KEY_DOWN) { selectedAppIndex = (selectedAppIndex + 1) % NUM_APPS; drawUI(); }
      if (cmd == KEY_UP) { selectedAppIndex = (selectedAppIndex + NUM_APPS - 1) % NUM_APPS; drawUI(); }
      if (cmd == KEY_SELECT || cmd == KEY_RIGHT) {
        if (selectedAppIndex == 0) { currentScreen = SCREEN_FILES; loadFiles(); }
        else if (selectedAppIndex == 1) { 
          currentScreen = SCREEN_BLUETOOTH; 
          SerialBT.begin("espOS_Device"); 
          isBTActive = true; 
          currentBTState = BT_WAITING_FOR_NAME;
          incomingFileName = "";
          btBytesReceived = 0;
        }
        else if (selectedAppIndex == 2) { 
          currentScreen = SCREEN_BT_STREAM; 
          loadFiles(".wav"); 
          if (isA2DPActive) {
             streamState = STREAM_PLAYING; // Smart Jump to Playing screen
          } else {
             streamState = STREAM_SELECT_FILE;
             selectedFileIndex = 0; 
          }
        }
        else if (selectedAppIndex == 3) { currentScreen = SCREEN_CALC; calcDisplay = "0"; calcNewInput = true; }
        else if (selectedAppIndex == 4) { 
          currentScreen = SCREEN_MACRO; 
          if (!isMacroActive) {
            bleKeyboard.begin();
            isMacroActive = true;
          }
        }
        else if (selectedAppIndex == 5) { ESP.restart(); }
        drawUI();
      }
    } 
    else if (currentScreen == SCREEN_FILES) {
      if (cmd == KEY_DOWN) { selectedFileIndex = (selectedFileIndex + 1) % numFiles; drawUI(); }
      if (cmd == KEY_UP) { selectedFileIndex = (selectedFileIndex + numFiles - 1) % numFiles; drawUI(); }
      if (cmd == KEY_SELECT) {
        openFilePath = "/" + fileNames[selectedFileIndex];
        fileOffset = loadFileProgress(openFilePath);
        currentScreen = SCREEN_FILE_VIEWER;
        drawUI();
      }
    } 
    else if (currentScreen == SCREEN_BT_STREAM) {
      if (streamState == STREAM_PLAYING) {
        // Advanced Playback Controls
        if (cmd == 16) { // S16 Play / Pause
          isStreamPaused = !isStreamPaused;
          if (isStreamPaused && audioFile) saveFileProgress("/" + fileNames[playingFileIndex], audioFile.position());
          drawUI();
        }
        else if (cmd == KEY_RIGHT) { // S7 Fast Forward 5s
          if (audioFile) {
            long newPos = audioFile.position() + SECONDS_5_BYTES;
            if (newPos > audioFile.size()) newPos = audioFile.size();
            audioFile.seek(newPos);
            saveFileProgress("/" + fileNames[playingFileIndex], audioFile.position());
            drawUI();
          }
        }
        else if (cmd == KEY_SELECT) { // S11 Rewind 5s
          if (audioFile) {
            long newPos = audioFile.position() - SECONDS_5_BYTES;
            if (newPos < 44) newPos = 44; 
            audioFile.seek(newPos);
            saveFileProgress("/" + fileNames[playingFileIndex], audioFile.position());
            drawUI();
          }
        }
        else if (cmd == KEY_DOWN) { switchTrack(1); } // Next Track
        else if (cmd == KEY_UP) { switchTrack(-1); } // Prev Track
      }
      else {
        // Selection Controls
        if (cmd == KEY_DOWN) { 
          if (streamState == STREAM_SELECT_FILE) selectedFileIndex = (selectedFileIndex + 1) % numFiles;
          else if (streamState == STREAM_SELECT_DEVICE && numDiscoveredDevices > 0) selectedDeviceIndex = (selectedDeviceIndex + 1) % numDiscoveredDevices;
          drawUI(); 
        }
        if (cmd == KEY_UP) { 
          if (streamState == STREAM_SELECT_FILE) selectedFileIndex = (selectedFileIndex + numFiles - 1) % numFiles;
          else if (streamState == STREAM_SELECT_DEVICE && numDiscoveredDevices > 0) selectedDeviceIndex = (selectedDeviceIndex + numDiscoveredDevices - 1) % numDiscoveredDevices;
          drawUI(); 
        }
        if (cmd == KEY_SELECT || cmd == 16) {
          if (streamState == STREAM_SELECT_FILE && numFiles > 0) {
            if (isA2DPActive) {
                if (audioFile) {
                    saveFileProgress("/" + fileNames[playingFileIndex], audioFile.position());
                    audioFile.close();
                }
                playingFileIndex = selectedFileIndex;
                audioFile = SD.open("/" + fileNames[playingFileIndex]);
                if (audioFile) {
                    long historyOffset = loadFileProgress("/" + fileNames[playingFileIndex]);
                    if (historyOffset >= 44 && historyOffset < audioFile.size()) audioFile.seek(historyOffset);
                    else audioFile.seek(44);
                    isStreamPaused = false;
                    trackFinished = false;
                }
                streamState = STREAM_PLAYING;
                drawUI();
            } else {
                streamState = STREAM_SCANNING; drawUI();
                
                SerialBT.begin("espOS_Scanner");
                BTScanResults* res = SerialBT.discover(5000); 
                numDiscoveredDevices = 0;
                for(int i = 0; i < res->getCount() && numDiscoveredDevices < MAX_BT_DEVICES; i++) {
                    String dName = res->getDevice(i)->getName().c_str();
                    if(dName.length() > 0) discoveredDevices[numDiscoveredDevices++] = dName;
                }
                SerialBT.end(); 
                
                streamState = STREAM_SELECT_DEVICE; selectedDeviceIndex = 0; drawUI();
            }
          } 
          else if (streamState == STREAM_SELECT_DEVICE && numDiscoveredDevices > 0) {
            if (!isA2DPActive) {
              playingFileIndex = selectedFileIndex;
              audioFile = SD.open("/" + fileNames[playingFileIndex]);
              if (audioFile) {
                long historyOffset = loadFileProgress("/" + fileNames[playingFileIndex]);
                if (historyOffset >= 44 && historyOffset < audioFile.size()) audioFile.seek(historyOffset);
                else audioFile.seek(44); 
                
                isStreamPaused = false;
                trackFinished = false;
                a2dp_source.start(discoveredDevices[selectedDeviceIndex].c_str(), get_audio_data); 
                a2dp_source.set_volume(a2dpVolume);
                isA2DPActive = true;
                streamState = STREAM_PLAYING;
              } else {
                streamState = STREAM_SELECT_FILE; 
              }
            }
            drawUI();
          }
        }
      }
    }
    else if (currentScreen == SCREEN_CALC) { handleCalculatorInput(cmd); drawUI(); }
    else if (currentScreen == SCREEN_MACRO) {
      if (bleKeyboard.isPaired()) {
        if (cmd == 16) { bleKeyboard.tap(MEDIA_PLAY_PAUSE); }
        else if (cmd == KEY_RIGHT) { bleKeyboard.tap(MEDIA_NEXT_TRACK); }
        else if (cmd == KEY_SELECT) { bleKeyboard.tap(MEDIA_PREV_TRACK); }
        else if (cmd == KEY_DOWN) { bleKeyboard.tap(MEDIA_MUTE); }
        drawUI();
      }
    }
    else if (currentScreen == SCREEN_FILE_VIEWER) {
      if (cmd == KEY_DOWN && (fileOffset + BYTES_PER_PAGE < currentFileSize)) { fileOffset += BYTES_PER_PAGE; saveFileProgress(openFilePath, fileOffset); drawUI(); }
      if (cmd == KEY_UP) { fileOffset = max(0L, fileOffset - BYTES_PER_PAGE); saveFileProgress(openFilePath, fileOffset); drawUI(); }
    }
  }

  // Auto-Play monitoring loop
  if (isA2DPActive && trackFinished && !isStreamPaused) {
      switchTrack(0); 
  }

  // Background Buffered BT Sync (Optimized for .WAV & .TXT)
  if (currentScreen == SCREEN_BLUETOOTH && isBTActive && SerialBT.available()) {
    if (currentBTState == BT_WAITING_FOR_NAME) {
      incomingFileName = SerialBT.readStringUntil('\n'); incomingFileName.trim();
      
      if (incomingFileName.endsWith(".txt") || incomingFileName.endsWith(".TXT") || 
          incomingFileName.endsWith(".wav") || incomingFileName.endsWith(".WAV")) {
        btFile = SD.open("/" + incomingFileName, FILE_WRITE); 
        if (btFile) {
          currentBTState = BT_RECEIVING_DATA; 
          drawUI();
        }
      }
    } else {
      uint8_t buffer[128];
      int avail = SerialBT.available();
      while (avail > 0) {
        int toRead = avail;
        if (toRead > 128) toRead = 128;
        int bytesRead = SerialBT.readBytes(buffer, toRead);
        if (bytesRead > 0) {
          btFile.write(buffer, bytesRead); 
          btBytesReceived += bytesRead; 
        }
        avail = SerialBT.available();
      }
      if (millis() % 1000 < 200) drawUI();
    }
  }

  // Auto-refresh UI elements like battery
  if (millis() - lastDisplayUpdate > 8000) {
    lastDisplayUpdate = millis();
    if (currentScreen != SCREEN_FILE_VIEWER && currentScreen != SCREEN_BT_STREAM) drawUI();
  }
}