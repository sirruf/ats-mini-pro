#include "Common.h"
#include "Utils.h"
#include "Menu.h"
#include "Ui.h"

// Tuning delays after rx.setFrequency()
#define TUNE_DELAY_DEFAULT 30
#define TUNE_DELAY_FM      60
#define TUNE_DELAY_AM_SSB  80

#define SCAN_POLL_TIME    10 // Tuning status polling interval (msecs)
#define SCAN_POINTS      200 // Number of frequencies to scan

#define SCAN_OFF    0   // Scanner off, no data
#define SCAN_RUN    1   // Scanner running
#define SCAN_DONE   2   // Scanner done, valid data in scanData[]

static struct
{
  uint8_t rssi;
  uint8_t snr;
} scanData[SCAN_POINTS];

static uint32_t scanTime = millis();
static uint8_t  scanStatus = SCAN_OFF;

static uint16_t scanStartFreq;
static uint16_t scanStep;
static uint16_t scanCount;
static uint8_t  scanMinRSSI;
static uint8_t  scanMaxRSSI;
static uint8_t  scanMinSNR;
static uint8_t  scanMaxSNR;

static inline uint8_t min(uint8_t a, uint8_t b) { return(a<b? a:b); }
static inline uint8_t max(uint8_t a, uint8_t b) { return(a>b? a:b); }

float scanGetRSSI(uint16_t freq)
{
  // Input frequency must be in range of existing data
  if((scanStatus!=SCAN_DONE) || (freq<scanStartFreq) || (freq>=scanStartFreq+scanStep*scanCount))
    return(0.0);

  uint8_t result = scanData[(freq - scanStartFreq) / scanStep].rssi;
  return((result - scanMinRSSI) / (float)(scanMaxRSSI - scanMinRSSI + 1));
}

float scanGetSNR(uint16_t freq)
{
  // Input frequency must be in range of existing data
  if((scanStatus!=SCAN_DONE) || (freq<scanStartFreq) || (freq>=scanStartFreq+scanStep*scanCount))
    return(0.0);

  uint8_t result = scanData[(freq - scanStartFreq) / scanStep].snr;
  return((result - scanMinSNR) / (float)(scanMaxSNR - scanMinSNR + 1));
}

// ---- UI-facing accessors for the LVGL bandscope (index-based) ----
uint8_t  scanGetStatus()      { return scanStatus; }
int      scanGetCount()       { return scanCount; }
uint16_t scanGetStartFreq()   { return scanStartFreq; }
uint16_t scanGetStep()        { return scanStep; }
uint8_t  scanGetRSSIRaw(int i){ return (i >= 0 && i < scanCount) ? scanData[i].rssi : 0; }
uint8_t  scanGetSNRRaw(int i) { return (i >= 0 && i < scanCount) ? scanData[i].snr  : 0; }
uint8_t  scanRawMinRSSI()     { return scanMinRSSI; }
uint8_t  scanRawMaxRSSI()     { return scanMaxRSSI; }
uint8_t  scanRawMinSNR()      { return scanMinSNR; }
uint8_t  scanRawMaxSNR()      { return scanMaxSNR; }

static void scanInit(uint16_t centerFreq, uint16_t step)
{
  scanStep    = step;
  scanCount   = 0;
  scanMinRSSI = 255;
  scanMaxRSSI = 0;
  scanMinSNR  = 255;
  scanMaxSNR  = 0;
  scanStatus  = SCAN_RUN;
  scanTime    = millis();

  const Band *band = getCurrentBand();
  int freq = scanStep * (centerFreq / scanStep - SCAN_POINTS / 2);

  // Adjust to band boundaries
  if(freq + scanStep * (SCAN_POINTS - 1) > band->maximumFreq)
    freq = band->maximumFreq - scanStep * (SCAN_POINTS - 1);
  if(freq < band->minimumFreq)
    freq = band->minimumFreq;
  scanStartFreq = freq;

  // Clear scan data
  memset(scanData, 0, sizeof(scanData));
}

static bool scanTickTime()
{
  // Scan must be on
  if((scanStatus!=SCAN_RUN) || (scanCount>=SCAN_POINTS)) return(false);

  // Wait for the right time
  if(millis() - scanTime < SCAN_POLL_TIME) return(true);

  // This is our current frequency to scan
  uint16_t freq = scanStartFreq + scanStep * scanCount;

  // Poll for the tuning status
  rx.getStatus(0, 0);
  if(!rx.getTuneCompleteTriggered())
  {
    scanTime = millis();
    return(true);
  }

  // If frequency not yet set, set it and wait until next call to measure
  if(rx.getCurrentFrequency() != freq)
  {
    rx.setFrequency(freq); // Implies tuning delay
    scanTime = millis() - SCAN_POLL_TIME;
    return(true);
  }

  // Measure RSSI/SNR values
  rx.getCurrentReceivedSignalQuality();
  scanData[scanCount].rssi = rx.getCurrentRSSI();
  scanData[scanCount].snr  = rx.getCurrentSNR();

  // Measure range of values
  scanMinRSSI = min(scanData[scanCount].rssi, scanMinRSSI);
  scanMaxRSSI = max(scanData[scanCount].rssi, scanMaxRSSI);
  scanMinSNR  = min(scanData[scanCount].snr, scanMinSNR);
  scanMaxSNR  = max(scanData[scanCount].snr, scanMaxSNR);

  // Next frequency to scan
  freq += scanStep;

  // Set next frequency to scan or expire scan
  if((++scanCount >= SCAN_POINTS) || !isFreqInBand(getCurrentBand(), freq) || checkStopSeeking())
    scanStatus = SCAN_DONE;
  else
    rx.setFrequency(freq); // Implies tuning delay

  // Save last scan time
  scanTime = millis() - SCAN_POLL_TIME;

  // Return current scan status
  return(scanStatus==SCAN_RUN);
}

//
// Run entire scan once
//
void scanRun(uint16_t centerFreq, uint16_t step)
{
  // Set tuning delay
  rx.setMaxDelaySetFrequency(currentMode == FM ? TUNE_DELAY_FM : TUNE_DELAY_AM_SSB);
  // Mute the audio
  muteOn(MUTE_TEMP, true);
  // Flag is set by rotary encoder and cleared on seek/scan entry
  seekStop = false;
  // Save current frequency
  uint16_t curFreq = rx.getFrequency();
  // Scan the whole range
  for(scanInit(centerFreq, step) ; scanTickTime(););
  // Restore current frequency
  rx.setFrequency(curFreq);
  // Unmute the audio
  muteOn(MUTE_TEMP, false);
  // Restore tuning delay
  rx.setMaxDelaySetFrequency(TUNE_DELAY_DEFAULT);
}

//
// ---- Web spectrum sweep (GET /api/scan) ----
// The web task only asks for a sweep; the main loop runs it, so that the chip and
// the screen are never used from two tasks at once. The device bandscope data
// (scanData[]) is left alone.
//
static uint8_t  sweepRSSI[SWEEP_MAX];
static uint8_t  sweepSNR[SWEEP_MAX];
static volatile uint8_t  sweepState = SWEEP_IDLE;
static volatile bool     sweepStopAsked = false;
static volatile uint16_t sweepDone = 0;
static uint16_t sweepFrom, sweepStep, sweepCount;

bool sweepBusy()             { return sweepState==SWEEP_PENDING || sweepState==SWEEP_RUNNING; }
uint8_t  sweepGetState()     { return sweepState; }
uint16_t sweepGetFrom()      { return sweepFrom; }
uint16_t sweepGetStep()      { return sweepStep; }
uint16_t sweepGetCount()     { return sweepCount; }
uint16_t sweepGetDone()      { return sweepDone; }
uint8_t  sweepGetRSSI(int i) { return sweepRSSI[i]; }
uint8_t  sweepGetSNR(int i)  { return sweepSNR[i]; }
void sweepStop()             { if(sweepBusy()) sweepStopAsked = true; }

// The caller checks that all frequencies are inside the current band
bool sweepRequest(uint16_t from, uint16_t step, uint16_t count)
{
  if(sweepBusy() || !step || count<2 || count>SWEEP_MAX) return(false);
  sweepFrom = from;
  sweepStep = step;
  sweepCount = count;
  sweepDone = 0;
  sweepStopAsked = false;
  sweepState = SWEEP_PENDING;
  return(true);
}

// Called from loop(). Returns true after a sweep, so that the screen gets redrawn.
bool sweepTickTime()
{
  if(sweepState!=SWEEP_PENDING) return(false);
  sweepState = SWEEP_RUNNING;

  uiScanBusy();
  rx.setMaxDelaySetFrequency(currentMode == FM ? TUNE_DELAY_FM : TUNE_DELAY_AM_SSB);
  muteOn(MUTE_TEMP, true);
  seekStop = false;
  uint16_t curFreq = rx.getFrequency();

  // Turning or pressing the knob stops the sweep too
  for(int i=0 ; i<sweepCount && !sweepStopAsked && !checkStopSeeking() ; i++)
  {
    rx.setFrequency(sweepFrom + sweepStep * i); // Implies tuning delay
    for(int n=0 ; n<20 ; n++)
    {
      rx.getStatus(0, 0);
      if(rx.getTuneCompleteTriggered()) break;
      delay(SCAN_POLL_TIME);
    }
    rx.getCurrentReceivedSignalQuality();
    sweepRSSI[i] = rx.getCurrentRSSI();
    sweepSNR[i]  = rx.getCurrentSNR();
    sweepDone = i + 1;
  }

  rx.setFrequency(curFreq);
  muteOn(MUTE_TEMP, false);
  rx.setMaxDelaySetFrequency(TUNE_DELAY_DEFAULT);
  // Knob turns made to stop the sweep must not retune the radio afterwards
  consumeEncoderCounts();
  uiScanDone();
  sweepState = sweepDone>=sweepCount? SWEEP_DONE : SWEEP_STOPPED;
  return(true);
}
