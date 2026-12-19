/*********
  Split Flap ESP Master
*********/
#include <Arduino.h>
#include <ESP8266WiFi.h>
#include <ESPAsyncTCP.h>
#include <ESPAsyncWebServer.h>
#include "LittleFS.h"
#include <Arduino_JSON.h>
#include <Wire.h>
#include <NTPClient.h>
#include <WiFiUdp.h>
#include <ezTime.h>
#include <ArduinoOTA.h>
#include <PubSubClient.h>


#define BAUDRATE 115200
#define ANSWERSIZE 1 //Size of unit's request answer
#define UNITSAMOUNT 10 //Amount of connected units !IMPORTANT!
#define FLAPAMOUNT 45 //Amount of Flaps in each unit
#define MINSPEED 1 //min Speed
#define MAXSPEED 12 //max Speed
#define ESPLED 1 //Blue LED on ESP01
//#define serial //uncomment for serial debug messages, no serial messages if this whole line is a comment!

// NETWORK CREDENTIALS: copy secrets.h.example to secrets.h and fill in your values (secrets.h is not tracked by git)
#include "secrets.h"
const char* ssid = WIFI_SSID;
const char* password = WIFI_PASSWORD;
const char* otaPassword = OTA_PASSWORD; //password for firmware updates over WiFi

// Change this to your timezone, use the TZ database name
// https://en.wikipedia.org/wiki/List_of_tz_database_time_zones
String timezoneString = "Europe/Berlin";

// If you want to have a different date or clock format change these two
// Complete table with every char: https://github.com/ropg/ezTime#getting-date-and-time
String dateFormat = "d.m.Y"; //Examples: d.m.Y -> 11.09.2021, D M y -> SAT SEP 21
String clockFormat = "H:i"; // Examples: H:i -> 21:19, h:ia -> 09:19PM


const char letters[] = {' ', 'A', 'B', 'C', 'D', 'E', 'F', 'G', 'H', 'I', 'J', 'K', 'L', 'M', 'N', 'O', 'P', 'Q', 'R', 'S', 'T', 'U', 'V', 'W', 'X', 'Y', 'Z', '$', '&', '#', '0', '1', '2', '3', '4', '5', '6', '7', '8', '9', ':', '.', '-', '?', '!'};
int displayState[UNITSAMOUNT];
//calibration offsets over WiFi: the web handlers only store the request, the i2c work is done in the loop
#define CMD_SETOFFSET 254 //must match the unit firmware
volatile int pendingOffsetUnit = -1; //index of unit that should get a new offset, -1 = none
volatile int pendingOffsetValue = 0;
volatile bool offsetsRefreshRequested = true;
int unitOffsets[UNITSAMOUNT]; //last offsets read from the units, -1 = no answer
String writtenLast;
unsigned long previousMillis = 0;

// Create AsyncWebServer object on port 80
AsyncWebServer server(80);

// Search for parameter in HTTP POST request
const char* PARAM_ALIGNMENT = "alignment";
const char* PARAM_SPEEDSLIDER = "speedslider";
const char* PARAM_DEVICEMODE = "devicemode";
const char* PARAM_INPUT_1 = "input1";

//Variables to save values from HTML form
String alignment;
String speedslider;
String devicemode;
String input1;

// File paths to save input values permanently
const char* alignmentPath = "/alignment.txt";
const char* speedsliderPath = "/speedslider.txt";
const char* devicemodePath = "/devicemode.txt";

JSONVar values;

Timezone timezone; //create ezTime timezone object


void setup() {
  // Serial port for debugging purposes
#ifdef serial
  Serial.begin(BAUDRATE);
  Serial.println("master start");
#endif

  //deactivate I2C if debugging the ESP, otherwise serial does not work
#ifndef serial
  Wire.begin(1, 3); //For ESP01 only
#endif
  //Wire.begin(D1, D2); //For NodeMCU testing only SDA=D1 and SCL=D2

  initWiFi(); //initializes WiFi
  ArduinoOTA.setHostname("SplitFlap");
  ArduinoOTA.setPassword(otaPassword);
  ArduinoOTA.begin(); //allows firmware updates over WiFi
  initFS(); //initializes filesystem
  loadFSValues(); //loads initial values from filesystem
  initMqtt(); //Home Assistant integration, connects in the loop

  //ezTime initialization
  waitForSync();
  timezone.setLocation(timezoneString);

  // Web Server Root URL
  server.on("/", HTTP_GET, [](AsyncWebServerRequest * request) {
    request->send(LittleFS, "/index.html", "text/html");
  });

  server.serveStatic("/", LittleFS, "/");

  server.on("/values", HTTP_GET, [](AsyncWebServerRequest * request) {
    String json = getCurrentInputValues();
    request->send(200, "application/json", json);
    json = String();
  });

  //debug: last answer of every unit (0 idle, 1 moving, -1 no answer, 9 not polled)
  server.on("/units", HTTP_GET, [](AsyncWebServerRequest * request) {
    String s = "[";
    for (int i = 0; i < UNITSAMOUNT; i++) {
      s += String(displayState[i]);
      if (i < UNITSAMOUNT - 1) s += ",";
    }
    s += "]";
    request->send(200, "application/json", s);
  });

  //set calibration offset of a unit: /offset?unit=1..UNITSAMOUNT&value=steps (unit 1 is the leftmost)
  server.on("/offset", HTTP_GET, [](AsyncWebServerRequest * request) {
    if (!request->hasParam("unit") || !request->hasParam("value")) {
      request->send(400, "text/plain", "usage: /offset?unit=1.." + String(UNITSAMOUNT) + "&value=0..2037");
      return;
    }
    int unit = request->getParam("unit")->value().toInt();
    int value = request->getParam("value")->value().toInt();
    if (unit < 1 || unit > UNITSAMOUNT || value < 0 || value > 2037) {
      request->send(400, "text/plain", "unit must be 1.." + String(UNITSAMOUNT) + ", value 0..2037");
      return;
    }
    if (pendingOffsetUnit != -1) {
      request->send(503, "text/plain", "busy, try again in a second");
      return;
    }
    pendingOffsetValue = value;
    pendingOffsetUnit = unit - 1;
    request->send(200, "text/plain", "unit " + String(unit) + ": offset " + String(value) + " sent, the unit homes again now");
  });

  //read calibration offsets of all units (refreshed about once per second, -1 = no answer)
  server.on("/offsets", HTTP_GET, [](AsyncWebServerRequest * request) {
    offsetsRefreshRequested = true;
    String s = "[";
    for (int i = 0; i < UNITSAMOUNT; i++) {
      s += String(unitOffsets[i]);
      if (i < UNITSAMOUNT - 1) s += ",";
    }
    s += "]";
    request->send(200, "application/json", s);
  });

  server.on("/", HTTP_POST, [](AsyncWebServerRequest * request) {
    int params = request->params();
    for (int i = 0; i < params; i++) {
      AsyncWebParameter* p = request->getParam(i);
      if (p->isPost()) {

        // HTTP POST alignment value
        if (p->name() == PARAM_ALIGNMENT) {
          alignment = p->value().c_str();
#ifdef serial
          Serial.print("Alignment set to: ");
          Serial.println(alignment);
#endif
          writeFile(LittleFS, alignmentPath, alignment.c_str());
        }

        // HTTP POST speed slider value
        if (p->name() == PARAM_SPEEDSLIDER) {
          speedslider = p->value().c_str();
#ifdef serial
          Serial.print("Speed set to: ");
          Serial.println(speedslider);
#endif
          writeFile(LittleFS, speedsliderPath, speedslider.c_str());
        }

        // HTTP POST mode value
        if (p->name() == PARAM_DEVICEMODE) {
          devicemode = p->value().c_str();
#ifdef serial
          Serial.print("Mode set to: ");
          Serial.println(devicemode);
#endif
          writeFile(LittleFS, devicemodePath, devicemode.c_str());
        }

        // HTTP POST input1 value
        if (p->name() == PARAM_INPUT_1) {
          input1 = p->value().c_str();
#ifdef serial
          Serial.print("Input 1 set to: ");
          Serial.println(input1);
#endif
        }
      }
    }
    request->send(LittleFS, "/index.html", "text/html");
  });
  server.begin();
#ifdef serial
  Serial.println("master ready");
#endif
}


void loop() {
  ArduinoOTA.handle(); //check for firmware updates over WiFi
  handleOffsetRequests(); //calibration offsets over WiFi
  handleMqtt(); //Home Assistant integration

  events(); //ezTime library function

  //Reset loop delay
  unsigned long currentMillis = millis();

  //Delay to not spam web requests
  if (currentMillis - previousMillis >= 1024) {
    previousMillis = currentMillis;

    //Mode Selection
    if (devicemode == "text") {
      showNewData(input1);
    } else if (devicemode == "date") {
      showDate();
    } else if (devicemode == "clock") {
      showClock();
    }
  }

}
