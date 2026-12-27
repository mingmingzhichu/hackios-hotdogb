#!/usr/bin/env python3
"""Patch the loader's charger protocol calls to the calling convention of the
phone's own Qualcomm UEFI drivers (hotdogb/SM8150):

  * ChargerExDxe (EFIChargerEx, revision 0x10003) declares its queries as
    GetChargerPresence(OUT BOOLEAN *), GetBatteryPresence(OUT BOOLEAN *),
    GetBatteryVoltage(OUT UINT32 *): no protocol self pointer.  Calling them
    with a self argument made the driver write its answer over the protocol's
    own revision field, so the loader's output variables stayed 0.
  * QcomChargerDxeLA (revision 0x10009) has a larger interface table than the
    five slots the loader assumed: Initialize() at +0x08 takes the enable flag
    alone, while GetChargingAction() is at +0x48 and is called as
    GetChargingAction(action, status, display) -- the same call
    QcomChargerApp makes.  The old call hit another entry and left both the
    action and the battery status untouched.

Usage: charger-protocol.py PATH_TO_HAKIOS_CHECKOUT
"""
import sys
from pathlib import Path

root = Path(sys.argv[1])

def sub(rel, old, new):
    p = root / rel
    b = p.read_bytes()
    crlf = b.count(b'\r\n') > 0
    t = b.replace(b'\r\n', b'\n').decode()
    if t.count(old) == 0:
        if t.count(new.rstrip('\n')) == 1:
            print('already patched:', rel)
            return
        raise SystemExit('charger-protocol: pattern not found in %s: %r' % (rel, old[:70]))
    if t.count(old) != 1:
        raise SystemExit('charger-protocol: pattern appears %d times in %s' % (t.count(old), rel))
    t = t.replace(old, new, 1)
    if crlf:
        t = t.replace('\n', '\r\n')
    p.write_bytes(t.encode())
    print('patched:', rel)

sub('arch/arm64/boot/efi.h',
'''/*
 * Qualcomm's open ChargerEx protocol.  The protocol is implemented by the
 * stock ChargerExDxe of a phone's UEFI image (it was found in one) and is safe to use for
 * read-only charger/battery queries while boot services remain resident.
 */
typedef struct efi_charger_ex {
\tuint64_t revision;
\tefi_status (EFIAPI *get_charger_presence)(struct efi_charger_ex *self, uint8_t *present);
\tefi_status (EFIAPI *get_battery_presence)(struct efi_charger_ex *self, uint8_t *present);
\tefi_status (EFIAPI *get_battery_voltage)(struct efi_charger_ex *self, uint32_t *millivolts);
\tefi_status (EFIAPI *is_offmode_charging)(struct efi_charger_ex *self, uint8_t *offmode);
\tefi_status (EFIAPI *is_power_ok)(struct efi_charger_ex *self, uint32_t type, void *info);
} efi_charger_ex;

/*
 * The first public entries of Xiaomi's Qualcomm charger protocol.  Its GUID,
 * revision and function layout are taken from the QcomChargerDxeLA.efi and
 * QcomChargerApp.efi shipped in this repository.  get_charging_action is used
 * only as a status read: the loader never calls take_action and therefore does
 * not change current/voltage limits or bypass the firmware's JEITA checks.
 */
typedef struct efi_qcom_charger {
\tuint64_t revision;
\tefi_status (EFIAPI *initialize)(struct efi_qcom_charger *self, uint8_t enable);
\tvoid *reserved_10;
\tvoid *reserved_18;
\tefi_status (EFIAPI *get_charging_action)(struct efi_qcom_charger *self, uint32_t *action, void *battery_status,
\t    uint8_t display);
\tefi_status (EFIAPI *take_action)(struct efi_qcom_charger *self, uint32_t action, const void *battery_status);
} efi_qcom_charger;
''',
'''/*
 * Qualcomm's open ChargerEx protocol (EFIChargerEx.h, revision 0x10003, the
 * interface ChargerExDxe publishes).  Its queries take only their output
 * pointers -- there is no protocol self argument.
 */
typedef struct efi_charger_ex {
\tuint64_t revision;
\tefi_status (EFIAPI *get_charger_presence)(uint8_t *present);
\tefi_status (EFIAPI *get_battery_presence)(uint8_t *present);
\tefi_status (EFIAPI *get_battery_voltage)(uint32_t *millivolts);
\tefi_status (EFIAPI *is_offmode_charging)(uint8_t *offmode);
\tefi_status (EFIAPI *is_power_ok)(uint32_t type, void *info);
} efi_charger_ex;

/*
 * Qualcomm's charger protocol as QcomChargerDxeLA publishes it on SM8150
 * (GUID, revision 0x10009 and slot offsets read from that driver's interface
 * table): initialize takes the enable flag alone, GetChargingAction is at
 * +0x48 and is called as GetChargingAction(action, status, display), the call
 * QcomChargerApp makes.  TakeAction at +0x50 is the other half of that pair:
 * the charging state machine lives there (QcomChargerApp calls Get then
 * Take(action, info)); Get alone only reads.  The loader calls Take while a
 * charger is attached, so the firmware starts and keeps the charge going --
 * current/voltage limits and JEITA stay the firmware's, applied inside Take.
 */
typedef struct efi_qcom_charger {
\tuint64_t revision;
\tefi_status (EFIAPI *initialize)(uint8_t enable);
\tvoid *reserved_10[7];
\tefi_status (EFIAPI *get_charging_action)(uint32_t *action, void *battery_status, uint8_t display);
\tefi_status (EFIAPI *take_action)(uint32_t action, void *battery_status);
} efi_qcom_charger;
''')

sub('arch/arm64/boot/src/charger.c',
    'presence_status = CHARGER_EX->get_battery_presence(CHARGER_EX, &present);',
    'presence_status = CHARGER_EX->get_battery_presence(&present);')
sub('arch/arm64/boot/src/charger.c',
    'charger_status = CHARGER_EX->get_charger_presence(CHARGER_EX, &plugged);',
    'charger_status = CHARGER_EX->get_charger_presence(&plugged);')
sub('arch/arm64/boot/src/charger.c',
    'voltage_status = CHARGER_EX->get_battery_voltage(CHARGER_EX, &voltage);',
    'voltage_status = CHARGER_EX->get_battery_voltage(&voltage);')
sub('arch/arm64/boot/src/charger.c',
    'gauge_status = QCOM_CHARGER->get_charging_action(QCOM_CHARGER, &action, &status, 0);',
    'gauge_status = QCOM_CHARGER->get_charging_action(&action, &status, 1);')

# The action the firmware asked for is carried out with TakeAction(action, status): the charging
# state machine is that call's (QcomChargerApp calls Get then Take the same way), and Get alone
# only reads.  With XNU running nothing else ever started a charge.  Only while a charger is
# attached: with none, the actions are waits and the firmware's own shutdown orders, not for a
# running kernel to carry out.  Current/voltage limits and JEITA stay the firmware's -- applied
# inside TakeAction.
sub('arch/arm64/boot/src/charger.c',
'''\t\t\tcharger_shared.charger_action = action;
\t\t\tif (status.battery_voltage_mv >= 2500''',
'''\t\t\tcharger_shared.charger_action = action;
\t\t\t/* (Get then Take, as QcomChargerApp: Take is the state machine) */
\t\t\tif (plugged) {
\t\t\t\tefi_status take_status = QCOM_CHARGER->take_action(action, &status);

\t\t\t\tif (EFI_ERROR(take_status)) {
\t\t\t\t\tcharger_shared.failures++;
\t\t\t\t\tif (charger_shared.failures < 8) {
\t\t\t\t\t\tprint("battery: take action=%x status=%x\\n", (uint64_t)action, (uint64_t)take_status);
\t\t\t\t\t}
\t\t\t\t}
\t\t\t}
\t\t\tif (status.battery_voltage_mv >= 2500''')

sub('arch/arm64/boot/src/charger_start.c',
    'init_status = QCOM_CHARGER->initialize(QCOM_CHARGER, 1);',
    'init_status = QCOM_CHARGER->initialize(1);')
print('charger protocol calls patched')
