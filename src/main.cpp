#include <Arduino.h>
#include <FlexCAN_T4.h>
#include <TeensyThreads.h>
#include <ctime>
#include <stdint.h>

#include <ArduinoJson.h>
#include <EEPROM.h>
#include <SparkFun_u-blox_GNSS_v3.h>

#include <ChannelManager.h>
#include <DBCMessage.h>
#include <DBCSignal.h>
#include <Logger.h>
#include <RPC.h>
#include <SignalConfig.h>

#define LED_PIN 13
#define DATALOG_PIN 2

#define SERIAL_USB_BAUDRATE 115200
#define SERIAL_XBEE_BAUDRATE 115200
#define GPS_INITIALIZE_TIMEOUT_MS 5000
#define GPS_I2C_CLOCK 400E3

#define DBC_FILEPATH "/LHRDB.json"
#define SIGNAL_CONFIG_FILEPATH "/SignalConfig.json"

ThreadWrap(Serial, serialUsbThreadSafe)
#define SERIAL_USB ThreadClone(serialUsbThreadSafe)

    ThreadWrap(Serial1, serialXbeeThreadSafe)
#define SERIAL_XBEE ThreadClone(serialXbeeThreadSafe)

        FlexCAN_T4<CAN1, RX_SIZE_256, TX_SIZE_256> Can0;

SFE_UBLOX_GNSS gnssModule;
uint32_t epoch;
uint32_t nanos;
int32_t lat;
int32_t lon;
int32_t alt;

// High-resolution local timing
volatile uint32_t gpsEpochBase = 0;        // GPS epoch from last update
volatile uint32_t gpsNanosBase = 0;        // GPS nanos from last update
volatile uint32_t localMicrosBase = 0;     // Local micros() at last GPS update
volatile bool gpsTimeValid = false;        // Whether GPS time is valid

JsonDocument doc;

Logger sdCard;

RadioReceiver xBee = RadioReceiver();

volatile uint8_t lastDatalogSwitchState = 1;
volatile uint8_t datalogSwitchState = 1;
volatile bool datalogFallingEdgeDetected = false;
volatile bool datalogRisingEdgeDetected = false;

volatile bool isLogging = false;

String filename;
volatile int32_t unixEpoch;

ChannelManager channelManager;

// Helper function to get high-resolution timestamp
void getHighResTimestamp(uint32_t &outEpoch, uint32_t &outMicros) {
  if (!gpsTimeValid) {
    // Fallback to millis if GPS not available
    outEpoch = 0;
    outMicros = millis() * 1000;
    return;
  }
  
  // Get current local time
  uint32_t currentMicros = micros();
  
  // Calculate elapsed time since last GPS update
  uint32_t elapsedMicros = currentMicros - localMicrosBase;
  
  // Calculate total microseconds
  uint64_t totalMicros = (uint64_t)gpsNanosBase / 1000 + elapsedMicros;
  
  // Calculate seconds and remaining microseconds
  uint32_t elapsedSeconds = totalMicros / 1000000;
  uint32_t remainingMicros = totalMicros % 1000000;
  
  outEpoch = gpsEpochBase + elapsedSeconds;
  outMicros = remainingMicros;
}

// Thread Co-routines
void transmitCANData() {
  JsonDocument transmitDoc;

  while (1) {
    // Get all transmitting channels
    std::vector<Channel *> radioTransmitChannels = channelManager.getRadioTransmitChannels();

    for (auto &curChannel : radioTransmitChannels) {
      // Add to JSON document
      std::string name = curChannel->getName();
      double value = curChannel->getScaledValue();
      double rawValue = curChannel->getRawValue();

      transmitDoc[name.c_str()] = value;

      // Log raw data if enabled
      if (curChannel->isRawLoggingEnabled()) {
        std::string rawName = name + "_raw";
        transmitDoc[rawName.c_str()] = rawValue;
      }
    }

    // Add GPS data to JSON document
    transmitDoc["lat"] = lat;
    transmitDoc["lon"] = lon;
    transmitDoc["alt"] = alt;
    transmitDoc["epoch"] = epoch;
    transmitDoc["nanos"] = nanos;

    // Serialize and send the JSON document
    serializeJson(transmitDoc, SERIAL_XBEE);
    SERIAL_XBEE.println();

    // Debug print
    serializeJsonPretty(transmitDoc, SERIAL_USB);
    SERIAL_USB.println();

    // Yield to next thread
    threads.yield();
  }
}

void writeSDCardData() {
  uint8_t ledState = HIGH;
  while (1) {
    if (isLogging) {
      // Pulse LED to indicate logging
      digitalWrite(LED_PIN, ledState);
      ledState = !ledState;

      char output[4096] = {0};
      serializeJson(doc, output);

      // Get high-resolution timestamp
      uint32_t logEpoch, logMicros;
      getHighResTimestamp(logEpoch, logMicros);

      // Serialize data and send that bitch
      // SERIAL_USB.println("Writing SD Data");
      sdCard.println(output, logEpoch, logMicros);
    }
    // Log CAN map every 1ms.
    threads.delay(50);
  }
}

void handleRXing() {
  while (1) {
    if (SERIAL_XBEE.available()) {
      char rxByte = SERIAL_XBEE.read();

      if (rxByte != -1) {
        xBee.parseFrame(rxByte);
      } else {
        threads.yield();
      }
    } else {
      threads.yield();
    }
  }
}

void monitorDatalogSwitch() {
  // Switch is pulled high, so we need to check for falling edge
  // to detect when the switch is pressed

  // 1 = Rising edge, 0 = Falling edge
  datalogSwitchState = digitalRead(DATALOG_PIN);

  if (datalogSwitchState == 0 && isLogging == false) {
    // Start datalogging
    if (!gnssModule.getDateValid() || !gnssModule.getTimeValid()) {
      // Failed GPS Init in time
      filename = "log_millis_" + String(millis()) + ".txt";
    } else {
      // Get the current time in Unix Epoch format
      unixEpoch = gnssModule.getUnixEpoch();
      filename = "log_epoch_" + String(unixEpoch) + ".txt";
    }

    sdCard.setFilename((char *)filename.c_str());
    SERIAL_USB.print("Starting log:");
    SERIAL_USB.println(filename);
    sdCard.startLogging();
    isLogging = true;
  } else if (datalogSwitchState == 1 && isLogging == true) {
    SERIAL_USB.println("Stopping logger");
    // Stop datalogging
    sdCard.stopLogging();
    isLogging = false;
  }
}

// ISR Callbacks
void gpsPVTCallback(UBX_NAV_PVT_data_t *ubxDataStruct) {
  std::tm timeinfo = {};
  timeinfo.tm_year = ubxDataStruct->year - 1900;
  timeinfo.tm_mon = ubxDataStruct->month - 1;
  timeinfo.tm_mday = ubxDataStruct->day;
  timeinfo.tm_hour = ubxDataStruct->hour;
  timeinfo.tm_min = ubxDataStruct->min;
  timeinfo.tm_sec = ubxDataStruct->sec;

  nanos = ubxDataStruct->nano;

  epoch = mktime(&timeinfo);
  lat = ubxDataStruct->lat;
  lon = ubxDataStruct->lon;
  alt = ubxDataStruct->hMSL;

  // Sync local timer with GPS time
  gpsEpochBase = epoch;
  gpsNanosBase = nanos;
  localMicrosBase = micros();
  gpsTimeValid = true;

  doc["lat"] = lat;
  doc["lon"] = lon;
  doc["alt"] = alt;
  doc["epoch"] = epoch;
  doc["nanos"] = nanos;
}

void onCANMessageCallback(const CAN_message_t &msg) {
  // Process the CAN message
  channelManager.processCANMessage(msg.id, msg.buf);

  // Log signals in the message
  if (isLogging) {
    std::vector<Channel *> channels = channelManager.getChannelsForId(msg.id);

    for (auto &curChannel : channels) {
      std::string name = curChannel->getName();
      double value = curChannel->getScaledValue();
      double rawValue = curChannel->getRawValue();
  
      doc[name.c_str()] = value;
  
      // Log raw data if enabled
      if (curChannel->isRawLoggingEnabled()) {
        std::string rawName = name + "_raw";
        doc[rawName.c_str()] = rawValue;
      }
    }
  }
}

// Initial Setup
void setupGPS() {
  int startTime = millis();
  while (gnssModule.begin() == false && (millis() - startTime) < GPS_INITIALIZE_TIMEOUT_MS) {
    SERIAL_USB.println(F("u-blox GNSS not detected at default I2C address. Retrying..."));
    delay(1000);
  }

  gnssModule.setI2COutput(COM_TYPE_UBX);

  // Enable L5 band for GPS
  gnssModule.setVal8(UBLOX_CFG_SIGNAL_GPS_L5_ENA, 1);

  // 40 Hz solutions update rate
  gnssModule.setNavigationFrequency(40);

  // Mark L5 signals as healthy - store in RAM and BBR
  gnssModule.setGPSL5HealthOverride(true);

  // Register the callback function
  gnssModule.setAutoPVTcallbackPtr(gpsPVTCallback);

  // Restart the GNSS to apply the L5 health override
  gnssModule.softwareResetGNSSOnly();

  SERIAL_USB.println("Initialized GPS I2C communication");
}

void waitForGPSFix(uint32_t msTimeout) {
  // Wait for GPS to get a fix (timeout after 15s)
  uint32_t startGPSInitTime = millis();
  while ((gnssModule.getTimeValid() == false || gnssModule.getDateValid() == false) &&
         (millis() - startGPSInitTime <= msTimeout)) {
    // Check for the arrival of new data and process it.
    gnssModule.checkUblox();

    // Check if any callbacks are waiting to be processed.
    gnssModule.checkCallbacks();

    SERIAL_USB.println("Waiting for GPS fix...");
    delay(500);
  }

  if (gnssModule.getTimeValid() && gnssModule.getDateValid()) {
    SERIAL_USB.println("GPS fix acquired!");
  } else {
    SERIAL_USB.println("Failed to acquire GPS fix");
  }
}

void setupCANBus() {
  Can0.begin();
  Can0.setBaudRate(1E6);
  Can0.setMaxMB(64);

  Can0.enableFIFO();
  Can0.enableFIFOInterrupt();
  Can0.onReceive(onCANMessageCallback);

  // Can0.mailboxStatus();
}

void setupSDCard() {
  uint8_t sdInitStatus = sdCard.initialize();
  if (sdInitStatus == 0) {
    SERIAL_USB.println("SD Card initialized successfully");
  } else {
    SERIAL_USB.println("SD Card initialization failed");
  }
}

void setupChannels() {
  // Load channel map from JSON files
  std::unordered_map<uint32_t, std::vector<Channel *>> channelMap =
      SignalConfigParser::getChannelMap(SIGNAL_CONFIG_FILEPATH, DBC_FILEPATH);

  // Add channels to the channel manager
  Serial.println("Adding following channels to channel manager");
  for (auto it = channelMap.begin(); it != channelMap.end(); it++) {
    for (Channel *curChannel : it->second) {
      Serial.println(curChannel->getName().c_str());
      channelManager.addChannel(curChannel);
    }
  }
}

void setup(void) {
  // Setup GPIO
  pinMode(LED_PIN, OUTPUT);
  pinMode(DATALOG_PIN, INPUT_PULLUP);
  attachInterrupt(digitalPinToInterrupt(DATALOG_PIN), monitorDatalogSwitch, CHANGE);
  digitalWrite(LED_PIN, HIGH);

  // UART Channel Setup
  SERIAL_USB.begin(SERIAL_USB_BAUDRATE);
  SERIAL_XBEE.begin(SERIAL_XBEE_BAUDRATE);

  // Intialize I2C Bus for GPS communication
  Wire.begin();
  Wire.setClock(GPS_I2C_CLOCK);

  // Setup Channels
  setupChannels();

  // Initialize GPS module
  setupGPS();
  waitForGPSFix(GPS_INITIALIZE_TIMEOUT_MS);

  setupSDCard();

  setupCANBus();

  // Dispatch threads
  // threads.addThread(handleRXing);
  threads.addThread(transmitCANData);

  // Allocate 16KB of stack memory for this thread.
  // Any less and you risk causing a stack overflow,
  // which will cause the Teensy to hard fault.
  //
  // Don't ask me how I know...
  threads.addThread(writeSDCardData, 0, 16384);

  digitalWrite(LED_PIN, LOW);
}

void loop() {
  // Check for the arrival of new data and process it.
  gnssModule.checkUblox();

  // Check if any callbacks are waiting to be processed.
  gnssModule.checkCallbacks();

  // Check FlexCAN event callbacks available
  Can0.events();
}
