#include "AudioPlayer.h"
#include "BluetoothManager.h"
#include "Visualizer.h"

Audio audio;
SPIClass sdSPI(HSPI);

// Called by the Audio library from the audio task with the decoded PCM,
// BEFORE volume/gain/equalizer. Keep it fast: no blocking, no printing.
void audio_process_raw_samples(int32_t* outBuff, int16_t validSamples) {
    vizPushStereoI32(outBuff, validSamples);
}

void readDirectory(String path) {
    if (xSemaphoreTake(dataMutex, portMAX_DELAY) == pdTRUE) {
        fileList.clear();
        selectedIndex = 0;

        if (path == "/") {
            fileList.push_back({"[ Bluetooth Mode ]", false});
        }

        File root = SD.open(path);
        if (root && root.isDirectory()) {
            File file = root.openNextFile();
            while (file) {
                String fname = String(file.name());
                if (file.isDirectory() || fname.endsWith(".mp3") || fname.endsWith(".wav") || fname.endsWith(".opus") || fname.endsWith(".aac") || fname.endsWith(".flac")) {
                    fileList.push_back({fname, file.isDirectory()});
                }
                file.close();
                file = root.openNextFile();
            }
            root.close();
        }
        xSemaphoreGive(dataMutex);
    }
}

void playSelectedItem() {
    if (fileList.empty()) return;
    
    FileItem selected = fileList[selectedIndex];

    if (selected.isDir) {
        if (currentPath == "/") currentPath += selected.name;
        else currentPath += "/" + selected.name;
        readDirectory(currentPath);
    } else {
        String fullPath = currentPath;
        if (!fullPath.endsWith("/")) fullPath += "/";
        fullPath += selected.name;

        snprintf(currentTrackName, sizeof(currentTrackName), "%s", selected.name.c_str());

        if (xSemaphoreTake(dataMutex, portMAX_DELAY) == pdTRUE) {
            snprintf(localTrackTitle, sizeof(localTrackTitle), "%s", selected.name.c_str());
            snprintf(localTrackArtist, sizeof(localTrackArtist), "Unknown Artist");
            xSemaphoreGive(dataMutex);
        }

        Serial.print("Opening file: ");
        Serial.println(fullPath);

        audio.stopSong(); 
        vTaskDelay(50 / portTICK_PERIOD_MS);

        if (xSemaphoreTake(dataMutex, portMAX_DELAY) == pdTRUE) {
            audio.connecttoFS(SD, fullPath.c_str());
            isPlaying = true;
            currentState = STATE_NOW_PLAYING;
            audioCurrentTime = 0;
            audioTotalTime = 0;
            xSemaphoreGive(dataMutex);
        }
    }
}

void playNextTrack() {
    if (fileList.empty()) return;

    int initialIndex = selectedIndex;
    bool foundNextAudio = false;

    for (size_t i = 0; i < fileList.size(); i++) {
        selectedIndex = (selectedIndex + 1) % fileList.size();
        if (!fileList[selectedIndex].isDir) {
            foundNextAudio = true;
            break;
        }
    }

    if (foundNextAudio) {
        playSelectedItem();
        Serial.println("Play next item");
    } else {
        selectedIndex = initialIndex;
        isPlaying = false;
    }
}

void playPrevTrack() {
    if (fileList.empty()) return;
    selectedIndex = (selectedIndex - 1 + fileList.size()) % fileList.size();
    if (fileList[selectedIndex].isDir) playPrevTrack();
    else playSelectedItem();
}


void my_audio_info(Audio::msg_t m) {
    switch (m.e) {
        case Audio::evt_eof:
            isPlaying = false;
            nextTrackRequested = true;
            break;

        case Audio::evt_id3data: {
            String meta = String(m.msg);
            if (xSemaphoreTake(dataMutex, (TickType_t)5) == pdTRUE) {
                if (meta.startsWith("Title:")) {
                    snprintf(localTrackTitle, sizeof(localTrackTitle), "%s", meta.substring(7).c_str());
                } else if (meta.startsWith("Artist:")) {
                    snprintf(localTrackArtist, sizeof(localTrackArtist), "%s", meta.substring(8).c_str());
                }
                xSemaphoreGive(dataMutex);
            }
            break;
        }

        default:
            break;
    }
}

void AudioTask(void *pvParameters) {
    sdSPI.begin(SD_SCK, SD_MISO, SD_MOSI, SD_CS);

    if (!SD.begin(SD_CS, sdSPI, 20000000)) {
        Serial.println("[AudioTask] Warning: SD Card tidak terdeteksi atau error!");
        
        isSdAvailable = false;

    } else {
        Serial.println("[AudioTask] SD Card berhasil diinisialisasi.");
        if (xSemaphoreTake(dataMutex, portMAX_DELAY) == pdTRUE) {
            isSdAvailable = true;
            xSemaphoreGive(dataMutex);
        }
        readDirectory(currentPath);
    }

    Audio::audio_info_callback = my_audio_info;

    // audio.settings.DMA_DESC_NUM = 16;
    // audio.settings.DMA_FRAME_NUM = 512;
    // audio.settings.VOL_FADING_SPEED = 20.0;

    audio.settings.IIR_FILTER = true;
    audio.settings.QUALITY_SLOPE = 0.707;
    audio.settings.FREQ_LS_HZ = 200;
    audio.settings.FREQ_PEAK_HZ = 1000;
    audio.settings.FREQ_HS_HZ = 8000;
    audio.setTone(0.0, 0.0, 3.0);

    audio.setPinout(I2S_BCLK, I2S_LRCK, I2S_DOUT);
    audio.setVolume(currentVolume);

    for (;;) {

        if (isSdAvailable && currentState != STATE_BLUETOOTH_MODE) {
            audio.loop();

            if (xSemaphoreTake(dataMutex, (TickType_t)2) == pdTRUE) {
                audioCurrentTime = audio.getAudioCurrentTime();
                audioTotalTime   = audio.getAudioFileDuration();
                xSemaphoreGive(dataMutex);
            }
            vizSetSampleRate(audio.getSampleRate());   // no-op unless the rate changed

            if (nextTrackRequested) {
                nextTrackRequested = false;
                vTaskDelay(100 / portTICK_PERIOD_MS); 
                Serial.println("[AudioTask] Playing next track safely...");
                playNextTrack();
            }
        }

        vTaskDelay(1 / portTICK_PERIOD_MS);
    }
}