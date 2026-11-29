#ifndef __CMDUI_H__
#define __CMDUI_H__

bool DriveImageWriteProtected(void);
void DrawDriveFrontLED(bool on, bool refresh);
bool PanelExitButton(bool canSwapDisk, bool& nextDisk);
bool PanelButtons(bool is1581);
void DrawDriveFront(void);
bool IECSetupHardware(void);
bool MoveOtherDrive(u8 from, u8 to);
void IECDelayUs(u32 us);
bool DriveSwapRaw(u8 target);
void GlobalSetDeviceID(u8 id);
void UpdateDriveFrontLED(void);

/* #define LOGSWAP 1*/
#ifdef LOGSWAP
#define SWAPLOG(...) \
	do { if (swapLogLen < (int)sizeof(swapLog)) swapLogLen += snprintf(swapLog + swapLogLen, sizeof(swapLog) - swapLogLen, __VA_ARGS__); } while (0)
void SwapLogWrite(void);
#else
#define SWAPLOG(...)
#define SwapLogWrite()
#endif

extern volatile u8 swapPendingTarget;	// SWAP waiting for a free bus
extern volatile bool lcdDriveFrontDirty;
// The CMD HD's device number before any of its SWAPs (0 = not known yet).
extern volatile u8 cmdhdOwnDevice;
extern bool lcdDriveFrontPending;
extern bool lcdDriveFrontLED;
extern char swapLog[8192];
extern int swapLogLen;
extern bool swapBusy;	// the last swap found the bus held and did nothing

#endif