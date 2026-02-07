#include <Arduino.h>
#include <SdFat.h>
#include <RingBuf.h>

#ifndef SRC_LOGGER_H_
#define SRC_LOGGER_H_

#define SD_CONFIG SdioConfig(FIFO_SDIO)
#define RING_BUF_CAPACITY 100000

// Estimated: 20 byte lines at 100Khz for 60 minutes
#define LOG_FILE_SIZE 20 * 100000 * 60

#define SECTOR_SIZE 512

class Logger {
    public:
        Logger();

        uint8_t initialize();
        void startLogging();
        void stopLogging();
        void println(char* line, uint32_t sec, uint32_t us);
        void writeCANMessage(uint32_t timestamp_sec, uint32_t timestamp_us, uint32_t can_id, const uint8_t* data, uint8_t len);
        void getFilename();
        void setFilename(char* name);
        uint8_t flushSector();
    private:
        String line;
        FsFile activeFile;
        SdFs sdCard;
        RingBuf<FsFile, RING_BUF_CAPACITY> ringBuffer;
        char filename[100];
        uint8_t openFile();
        void closeFile();
};

#endif
