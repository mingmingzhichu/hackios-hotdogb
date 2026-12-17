#include <Library/ConfigurationMapLib.h>

STATIC
EFI_CONFIGURATION_ENTRY_DESCRIPTOR
gConfigurationDescriptor[] = {
  // Configuration Map
  {"NumCpusFuseAddr", 0x5C04C},
  {"EnableShell", 0x1},
  {"SharedIMEMBaseAddr", 0x146BF000},
  {"DloadCookieAddr", 0x01FD3000},
  {"DloadCookieValue", 0x10},
  {"NumCpus", 8},
  {"NumActiveCores", 8},
  {"MaxLogFileSize", 0x400000},
  {"UefiMemUseThreshold", 0x77},
  {"USBHS1_Config", 0x0},
  {"UsbFnIoRevNum", 0x00010001},
  {"PwrBtnShutdownFlag", 0x0},
  {"Sdc1GpioConfigOn", 0x1E92},
  {"Sdc2GpioConfigOn", 0x1E92},
  {"Sdc1GpioConfigOff", 0xA00},
  {"Sdc2GpioConfigOff", 0xA00},
  {"EnableSDHCSwitch", 0x1},
  {"EnableUfsIOC", 1},
  {"UfsSmmuConfigForOtherBootDev", 1},
  // SecurityFlag and the TZ app region come from Project Aloha's oneplus-hotdogb
  // device package: the UFS IOMMU domain is created and attached through TZ/SCM, and
  // with a flag TZ does not accept the call fails with EFI_DEVICE_ERROR before any
  // storage is touched ("UFS IOMMU domain attach ARID 0x0 failed").
  {"SecurityFlag", 0xC4},
  {"TzAppsRegnAddr", 0x87900000},
  {"TzAppsRegnSize", 0x03E00000},
  {"EnableLogFsSyncInRetail", 0x0},
  {"EnableSecurityHoleForSplashPartition", 0x1},
  {"ShmBridgememSize", 0xA00000 },
  {"EnableMultiThreading", 1},
  {"MaxCoreCnt", 8},
  {"EarlyInitCoreCnt", 1},
  {"EnableDisplayThread", 0},
  {"EnableUefiSecAppDebugLogDump", 0x0},
  {"AllowNonPersistentVarsInRetail", 0x1},
  // Entries Aloha's map has and this one did not: drivers query them by name and get
  // zero when they are absent, which is worse than a wrong value for the boot config
  // and diagnostic registers.
  {"AbnormalResetOccurredOffset", 0x24},
  {"BootConfigRegAddr", 0x00786070},
  {"BootConfigRegMask", 0x0000003E},
  {"BootConfigRegOfset", 0x01},
  {"DBIDumpDDRBase", 0x82A00000},
  {"DDRThroughput", 6000000000},
  {"DetectRetailUserAttentionHotkey", 0x00},
  {"DetectRetailUserAttentionHotkeyCode", 0x17},
  {"EnableACPIFallback", 0x0},
  {"EnableDisplayImageFv", 0x0},
  {"EnableOEMSetupAppInRetail", 0x0},
  {"EnablePXE", 0x0},
  {"EnableSecondaryUFSforHLOS", 0},
  {"EnableVariablePolicyEngine", 7},
  {"GccCe1ClkCntlReg", 0x00152004},
  {"GccCe1ClkCntlVal", 0x00000038},
  {"MemoryCaptureModeOffset", 0x1C},
  {"PSHoldOffset", 0xC000},
  {"PSHoldSHFT", 0x0},
  {"SerialPortBufferSize", 0x8000},
  {"TzDiagOffset", 0x720},
  {"TzDiagSize", 0x2000}
};

VOID
GetConfigurationMap (
  OUT EFI_CONFIGURATION_ENTRY_DESCRIPTOR **ConfigurationDescriptor,
  OUT UINT8                               *ConfigurationDescriptorCount)
{
  // Pass Data
  *ConfigurationDescriptor      = gConfigurationDescriptor;
  *ConfigurationDescriptorCount = ARRAY_SIZE (gConfigurationDescriptor);
}
