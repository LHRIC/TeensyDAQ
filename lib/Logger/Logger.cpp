#include <Logger.h>
#include <TeensyThreads.h>

ThreadWrap(Serial, serialUsbThreadSafe3)
#define SERIAL_USB ThreadClone(serialUsbThreadSafe3)

Logger::Logger() {
}

uint8_t Logger::initialize() {
  SERIAL_USB.println("Initializing SD card...");

  // Initialize the SD.
  if (!sdCard.begin(SD_CONFIG)) {
    sdCard.initErrorHalt(&SERIAL_USB);
  }

  SERIAL_USB.println("card initialized.");
  return 0;
}

void Logger::startLogging() {
  // Open and preallocate file
  if (openFile() != 0) {
    SERIAL_USB.println("File Opening Failed");
  }

  SERIAL_USB.println("Filename is:");
  SERIAL_USB.println(filename);

}

uint8_t Logger::openFile() {
  if (!activeFile.open(filename, O_RDWR | O_CREAT | O_TRUNC)) {
    SERIAL_USB.println("open failed");
    return 1;
  }
  if (!activeFile.preAllocate((uint64_t) LOG_FILE_SIZE)) {
    SERIAL_USB.println("preAllocate failed\n");
    activeFile.close();
    return 1;
  }

  ringBuffer.begin(&activeFile);
  return 0;
};

void Logger::closeFile() {
  ringBuffer.sync();
  activeFile.truncate();
  activeFile.close();
}

void Logger::stopLogging() {
  closeFile();
}

/**
 * @brief Print a line to the active file
 * @param line The line to print
 * @param sec second timestamp
 * @param us microsecond timestamp
 */
void Logger::println(char *line, uint32_t sec, uint32_t us) {
  uint32_t ringBufferBytesUsed = ringBuffer.bytesUsed();

  if ((ringBufferBytesUsed + activeFile.curPosition()) >
      (LOG_FILE_SIZE - sizeof(line) + sizeof(sec) + sizeof(us))) {
    // FILE IS FULL!!!
    // TODO: DEAL WITH FULL FILE
    return;
  }

  // Flush sector if block device available
  uint8_t ret = flushSector();

  ringBuffer.print(String(sec, DEC) + ", " + String(us, DEC) + ": ");
  ringBuffer.println(line);
}

void Logger::getFilename() { SERIAL_USB.println(filename); }

void Logger::setFilename(char *name) { strcpy(filename, name); }

uint8_t Logger::flushSector() {
  size_t n = ringBuffer.bytesUsed();

  if (n >= SECTOR_SIZE && !activeFile.isBusy()) {
    if (ringBuffer.writeOut(SECTOR_SIZE) != SECTOR_SIZE) {
      // Failed writeout
      return 1;
    }
  } else {
    // ringBuffer bytesUsed <= 512 or file is currently being written to
    return 1;
  }

  return 0;
}

/**
 * @brief Write a raw CAN message to the log file
 * @param timestamp_sec Unix timestamp in seconds
 * @param timestamp_us Microsecond portion of timestamp
 * @param can_id CAN message ID
 * @param data Pointer to CAN message data buffer
 * @param len Length of CAN data (0-8 bytes)
 */
void Logger::writeCANMessage(uint32_t timestamp_sec, uint32_t timestamp_us, uint32_t can_id, const uint8_t* data, uint8_t len) {
  uint32_t ringBufferBytesUsed = ringBuffer.bytesUsed();
  
  // Estimate max line size: timestamp (20) + ID (10) + data (24) + spaces/newline = ~60 bytes
  if ((ringBufferBytesUsed + activeFile.curPosition()) > (LOG_FILE_SIZE - 64)) {
    // FILE IS FULL!!!
    // TODO: DEAL WITH FULL FILE
    return;
  }
  
  // Flush sector if block device available
  flushSector();
  
  // Format: <unix_timestamp>.<microseconds> <CAN_ID> <byte0> <byte1> ... <byteN>\n
  ringBuffer.print(String(timestamp_sec, DEC));
  ringBuffer.print(".");
  ringBuffer.print(String(timestamp_us, DEC));
  ringBuffer.print(" ");
  ringBuffer.print(String(can_id, HEX));
  
  for (uint8_t i = 0; i < len && i < 8; i++) {
    ringBuffer.print(" ");
    if (data[i] < 0x10) {
      ringBuffer.print("0");
    }
    ringBuffer.print(String(data[i], HEX));
  }
  
  ringBuffer.println();
}
