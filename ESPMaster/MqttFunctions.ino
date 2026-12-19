//MQTT with Home Assistant discovery.
//The display shows up in Home Assistant as device "Split-Flap" with:
//  text     message (text mode), select mode / alignment, number speed,
//  sensor   shown text, units not answering, binary_sensor moving,
//  number   calibration offset per unit (configuration entities).
//Broker and login are set in secrets.h (MQTT_HOST, MQTT_PORT, MQTT_USER, MQTT_PASSWORD).

#define MQTT_BASE "splitflap"
#define MQTT_DISCOVERY "homeassistant"
#define MQTT_RECONNECT_INTERVAL 5000
#define MQTT_UNIT_POLL_INTERVAL 2000

WiFiClient mqttWifiClient;
PubSubClient mqtt(mqttWifiClient);

unsigned long mqttLastReconnect = 0;
unsigned long mqttLastUnitPoll = 0;
bool mqttDiscoverySent = false;
bool mqttMoving = false;

//last published values, so only changes are sent
String mqttPubText, mqttPubMode, mqttPubAlignment, mqttPubSpeed, mqttPubShown, mqttPubMoving, mqttPubOffline;
int mqttPubOffsets[UNITSAMOUNT];

//characters the flaps can show (lowercase is converted to uppercase)
const char* MQTT_TEXT_PATTERN = "^[ A-Za-z0-9$&#:.?!-]*$";

void initMqtt() {
  mqtt.setServer(MQTT_HOST, MQTT_PORT);
  mqtt.setBufferSize(1024); //discovery payloads are larger than the default 256 bytes
  mqtt.setCallback(mqttCallback);
  for (int i = 0; i < UNITSAMOUNT; i++) mqttPubOffsets[i] = -2;
}

//called from loop() and while waiting for the display, never blocks for long
void handleMqtt() {
  if (WiFi.status() != WL_CONNECTED) return;

  if (!mqtt.connected()) {
    if (millis() - mqttLastReconnect < MQTT_RECONNECT_INTERVAL) return;
    mqttLastReconnect = millis();
    mqttConnect();
    return;
  }
  mqtt.loop();

  if (!mqttDiscoverySent) {
    mqttPublishDiscovery();
    mqttDiscoverySent = true;
  }
  mqttPublishStates();
}

void mqttConnect() {
  //last will: Home Assistant shows the device as unavailable if the master drops off
  if (!mqtt.connect("splitflap-master", MQTT_USER, MQTT_PASSWORD, MQTT_BASE "/status", 0, true, "offline")) return;
  mqtt.publish(MQTT_BASE "/status", "online", true);
  mqtt.subscribe(MQTT_BASE "/+/set");
  mqtt.subscribe(MQTT_BASE "/offset/+/set");
  mqtt.subscribe(MQTT_DISCOVERY "/status"); //Home Assistant restarted -> send discovery again
  mqttDiscoverySent = false;
  mqttForceRepublish();
}

void mqttForceRepublish() {
  mqttPubText = mqttPubMode = mqttPubAlignment = mqttPubSpeed = mqttPubShown = mqttPubMoving = mqttPubOffline = "\x01";
  for (int i = 0; i < UNITSAMOUNT; i++) mqttPubOffsets[i] = -2;
  offsetsRefreshRequested = true;
}

//only letters the flaps have, uppercase, at most UNITSAMOUNT characters
String mqttSanitizeText(String text) {
  text.toUpperCase();
  String out = "";
  for (unsigned int i = 0; i < text.length() && out.length() < UNITSAMOUNT; i++) {
    char c = text[i];
    out += (translateLettertoInt(c) == -1) ? ' ' : c;
  }
  return out;
}

void mqttCallback(char* topicChars, byte* payloadBytes, unsigned int length) {
  String topic = topicChars;
  String payload = "";
  for (unsigned int i = 0; i < length; i++) payload += (char)payloadBytes[i];

  if (topic == MQTT_DISCOVERY "/status") {
    if (payload == "online") {
      mqttDiscoverySent = false;
      mqttForceRepublish();
    }
    return;
  }

  if (topic == MQTT_BASE "/text/set") {
    input1 = mqttSanitizeText(payload);
    //showing a text implies text mode
    if (devicemode != "text") {
      devicemode = "text";
      writeFile(LittleFS, devicemodePath, devicemode.c_str());
    }
  } else if (topic == MQTT_BASE "/mode/set") {
    if (payload == "text" || payload == "clock" || payload == "date") {
      devicemode = payload;
      writeFile(LittleFS, devicemodePath, devicemode.c_str());
    }
  } else if (topic == MQTT_BASE "/alignment/set") {
    if (payload == "left" || payload == "center" || payload == "right") {
      alignment = payload;
      writeFile(LittleFS, alignmentPath, alignment.c_str());
    }
  } else if (topic == MQTT_BASE "/speed/set") {
    int speed = (int)payload.toFloat();
    if (speed >= 1 && speed <= 100) {
      speedslider = String(speed);
      writeFile(LittleFS, speedsliderPath, speedslider.c_str());
    }
  } else if (topic.startsWith(MQTT_BASE "/offset/") && topic.endsWith("/set")) {
    //splitflap/offset/<unit 1..UNITSAMOUNT>/set
    int unit = topic.substring(strlen(MQTT_BASE "/offset/"), topic.length() - 4).toInt();
    int value = (int)payload.toFloat();
    if (unit >= 1 && unit <= UNITSAMOUNT && value >= 0 && value <= 2037 && pendingOffsetUnit == -1) {
      pendingOffsetValue = value;
      pendingOffsetUnit = unit - 1;
    }
  }
  //states are published by mqttPublishStates() in the next loop
}

void mqttPublishIfChanged(const char* topic, const String& value, String& last) {
  if (value == last) return;
  if (mqtt.publish(topic, value.c_str(), true)) last = value;
}

void mqttPublishStates() {
  //poll the units for the moving / not answering state (the display loop only polls while it waits)
  if (millis() - mqttLastUnitPoll > MQTT_UNIT_POLL_INTERVAL) {
    mqttLastUnitPoll = millis();
    mqttMoving = isDisplayMoving();
  }

  String offline = "";
  int offlineCount = 0;
  for (int i = 0; i < UNITSAMOUNT; i++) {
    if (displayState[i] == -1) {
      if (offlineCount > 0) offline += ",";
      offline += String(i + 1);
      offlineCount++;
    }
  }
  String offlineJson = "{\"count\":" + String(offlineCount) + ",\"units\":\"" + offline + "\"}";

  mqttPublishIfChanged(MQTT_BASE "/text/state", input1, mqttPubText);
  mqttPublishIfChanged(MQTT_BASE "/mode/state", devicemode, mqttPubMode);
  mqttPublishIfChanged(MQTT_BASE "/alignment/state", alignment, mqttPubAlignment);
  mqttPublishIfChanged(MQTT_BASE "/speed/state", speedslider, mqttPubSpeed);
  mqttPublishIfChanged(MQTT_BASE "/shown/state", writtenLast, mqttPubShown);
  mqttPublishIfChanged(MQTT_BASE "/moving/state", mqttMoving ? "ON" : "OFF", mqttPubMoving);
  mqttPublishIfChanged(MQTT_BASE "/offline/state", offlineJson, mqttPubOffline);

  for (int i = 0; i < UNITSAMOUNT; i++) {
    if (unitOffsets[i] != mqttPubOffsets[i] && unitOffsets[i] >= 0) {
      String topic = MQTT_BASE "/offset/" + String(i + 1) + "/state";
      if (mqtt.publish(topic.c_str(), String(unitOffsets[i]).c_str(), true)) mqttPubOffsets[i] = unitOffsets[i];
    }
  }
  //keep the offsets fresh (they change only through this master, but a unit may restart)
  static unsigned long lastOffsetRefresh = 0;
  if (millis() - lastOffsetRefresh > 60000) {
    lastOffsetRefresh = millis();
    offsetsRefreshRequested = true;
  }
}

//common part of every discovery payload: device, availability and unique id
String mqttDiscoveryBase(const String& objectId, const String& name) {
  String p = "{\"name\":\"" + name + "\",";
  p += "\"uniq_id\":\"splitflap_" + objectId + "\",";
  p += "\"obj_id\":\"split_flap_" + objectId + "\",";
  p += "\"avty_t\":\"" MQTT_BASE "/status\",";
  p += "\"dev\":{\"ids\":[\"splitflap\"],\"name\":\"Split-Flap\",\"mf\":\"DIY\",\"mdl\":\"" + String(UNITSAMOUNT) + "-unit split-flap display\",";
  p += "\"cu\":\"http://" + WiFi.localIP().toString() + "\"}";
  return p;
}

void mqttPublishConfig(const char* component, const String& objectId, const String& payload) {
  String topic = MQTT_DISCOVERY "/" + String(component) + "/splitflap/" + objectId + "/config";
  mqtt.publish(topic.c_str(), payload.c_str(), true);
  mqtt.loop(); //keep the connection serviced between the larger messages
}

void mqttPublishDiscovery() {
  String p;

  p = mqttDiscoveryBase("message", "Message");
  p += ",\"cmd_t\":\"" MQTT_BASE "/text/set\",\"stat_t\":\"" MQTT_BASE "/text/state\"";
  p += ",\"max\":" + String(UNITSAMOUNT) + ",\"pattern\":\"" + String(MQTT_TEXT_PATTERN) + "\",\"icon\":\"mdi:message-text\"}";
  mqttPublishConfig("text", "message", p);

  p = mqttDiscoveryBase("mode", "Mode");
  p += ",\"cmd_t\":\"" MQTT_BASE "/mode/set\",\"stat_t\":\"" MQTT_BASE "/mode/state\"";
  p += ",\"options\":[\"text\",\"clock\",\"date\"],\"icon\":\"mdi:view-dashboard-variant\"}";
  mqttPublishConfig("select", "mode", p);

  p = mqttDiscoveryBase("alignment", "Alignment");
  p += ",\"cmd_t\":\"" MQTT_BASE "/alignment/set\",\"stat_t\":\"" MQTT_BASE "/alignment/state\"";
  p += ",\"options\":[\"left\",\"center\",\"right\"],\"icon\":\"mdi:format-align-center\"}";
  mqttPublishConfig("select", "alignment", p);

  p = mqttDiscoveryBase("speed", "Speed");
  p += ",\"cmd_t\":\"" MQTT_BASE "/speed/set\",\"stat_t\":\"" MQTT_BASE "/speed/state\"";
  p += ",\"min\":1,\"max\":100,\"step\":1,\"unit_of_meas\":\"%\",\"mode\":\"slider\",\"icon\":\"mdi:speedometer\"}";
  mqttPublishConfig("number", "speed", p);

  p = mqttDiscoveryBase("shown", "Shown text");
  p += ",\"stat_t\":\"" MQTT_BASE "/shown/state\",\"icon\":\"mdi:text-box-outline\"}";
  mqttPublishConfig("sensor", "shown", p);

  p = mqttDiscoveryBase("moving", "Moving");
  p += ",\"stat_t\":\"" MQTT_BASE "/moving/state\",\"dev_cla\":\"moving\"}";
  mqttPublishConfig("binary_sensor", "moving", p);

  p = mqttDiscoveryBase("units_not_answering", "Units not answering");
  p += ",\"stat_t\":\"" MQTT_BASE "/offline/state\",\"val_tpl\":\"{{ value_json.count }}\"";
  p += ",\"json_attr_t\":\"" MQTT_BASE "/offline/state\",\"stat_cla\":\"measurement\",\"ent_cat\":\"diagnostic\",\"icon\":\"mdi:alert-circle-outline\"}";
  mqttPublishConfig("sensor", "units_not_answering", p);

  for (int i = 1; i <= UNITSAMOUNT; i++) {
    String id = "offset_unit_" + String(i);
    p = mqttDiscoveryBase(id, "Offset unit " + String(i));
    p += ",\"cmd_t\":\"" MQTT_BASE "/offset/" + String(i) + "/set\",\"stat_t\":\"" MQTT_BASE "/offset/" + String(i) + "/state\"";
    p += ",\"min\":0,\"max\":2037,\"step\":1,\"unit_of_meas\":\"steps\",\"mode\":\"box\",\"ent_cat\":\"config\",\"icon\":\"mdi:tune-vertical\"}";
    mqttPublishConfig("number", id, p);
  }
}
