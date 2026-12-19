//checks for new message to show
void showNewData(String message) {
  if (writtenLast != message) {
    showMessage(message, convertSpeed(speedslider));
  }
  writtenLast = message;
}

//pushes message to units
void showMessage(String message, int flapSpeed) {

  //Format string per alignment choice
  if (alignment == "left") {
    message = leftString(message);
  } else if (alignment == "right") {
    message = rightString(message);
  } else if (alignment == "center") {
    message = centerString(message);
  }

  // wait while display is still moving
  while (isDisplayMoving()) {
#ifdef serial
    Serial.println("wait for display to stop");
#endif
    ArduinoOTA.handle(); //keep updates over WiFi possible while waiting
    handleOffsetRequests(); //keep offset changes over WiFi possible while waiting
    handleMqtt(); //keep Home Assistant connected while waiting
    delay(500);
  }

  Serial.println(message);
  for (int i = 0; i < UNITSAMOUNT; i++) {
    char currentLetter = message[i];
    int currentLetterPosition = translateLettertoInt(currentLetter);
#ifdef serial
    Serial.print("Unit Nr.: ");
    Serial.print(i);
    Serial.print(" Letter: ");
    Serial.print(message[i]);
    Serial.print(" Letter position: ");
    Serial.println(currentLetterPosition);
#endif
    //only write to unit if char exists in letter array
    if (currentLetterPosition != -1) {
      writeToUnit(i, currentLetterPosition, flapSpeed);
    }
  }
}

//translates char to letter position
int translateLettertoInt(char letterchar) {
  for (int i = 0; i < FLAPAMOUNT; i++) {
    if (letterchar == letters[i]) {
      return i;
    }
  }
  return -1;
}

//write letter position and speed in rpm to single unit
void writeToUnit(int address, int letter, int flapSpeed) {
  int sendArray[2] = {letter, flapSpeed}; //Array with values to send to unit

  Wire.beginTransmission(address);

  //Write values to send to slave in buffer
  for (unsigned int i = 0; i < sizeof sendArray / sizeof sendArray[0]; i++) {
#ifdef serial
    Serial.print("sendArray: ");
    Serial.println(sendArray[i]);
#endif
    Wire.write(sendArray[i]);
  }
  Wire.endTransmission(); //send values to unit
}


//checks if unit in display is currently moving
bool isDisplayMoving() {
  //Request all units moving state and write to array.
  //All units are polled in every pass (no early return), so every sleeping unit gets its wake up call at once.
  //Otherwise only one unit is woken per pass and with many units the first ones fall asleep again (after 2s) before the last one is reached.
  bool moving = false;
  for (int i = 0; i < UNITSAMOUNT; i++) {
    displayState[i] = checkIfMoving(i);
    if (displayState[i] == 1) {
#ifdef serial
      Serial.println("A unit in the display is busy");
#endif
      moving = true;

      //if unit is not available through i2c
    } else if (displayState[i] == -1) {
#ifdef serial
      Serial.println("A unit in the display is sleeping");
#endif
      moving = true;
    }
  }
#ifdef serial
  if (!moving) Serial.println("Display is standing still");
#endif
  return moving;
}

//checks if single unit is moving
int checkIfMoving(int address) {
  int active;
  Wire.requestFrom(address, ANSWERSIZE, 1);
  active = Wire.read();
#ifdef serial
  Serial.print(address);
  Serial.print(":");
  Serial.print(active);
  Serial.println();
#endif
  if (active == -1) {
#ifdef serial
    Serial.println("Try to wake up unit");
#endif
    Wire.beginTransmission(address);
    Wire.endTransmission();
    //delay(5);
  }
  return active;
}

//sends a pending offset change from the web interface and reads all offsets back if requested
void handleOffsetRequests() {
  if (pendingOffsetUnit != -1) {
    int unit = pendingOffsetUnit;
    int value = pendingOffsetValue;
    Wire.beginTransmission(unit); //wake up call, in case the unit sleeps
    Wire.endTransmission();
    delay(5);
    Wire.beginTransmission(unit);
    Wire.write(CMD_SETOFFSET);
    Wire.write(value & 0xFF);
    Wire.write((value >> 8) & 0xFF);
    Wire.endTransmission();
    pendingOffsetUnit = -1;
    offsetsRefreshRequested = true;
  }

  static unsigned long lastRefresh = 0;
  if (offsetsRefreshRequested && millis() - lastRefresh > 1000) {
    offsetsRefreshRequested = false;
    lastRefresh = millis();
    for (int i = 0; i < UNITSAMOUNT; i++) {
      unitOffsets[i] = -1;
      if (Wire.requestFrom(i, 3, 1) == 3) {
        Wire.read(); //status byte
        int lo = Wire.read();
        int hi = Wire.read();
        unitOffsets[i] = (int16_t)(lo | (hi << 8));
      } else {
        while (Wire.available()) Wire.read();
      }
    }
  }
}
