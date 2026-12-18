# Plugin `<name>`: <device family>

## 1. Identity and connection

USB IDs and product strings, network ports, address format `<name>:<locator>`, the bench unit's model and firmware.

## 2. Command protocol

Framing, prompts, error reporting, binary formats; the full command list as the device reports it; a table of commands
that must never be sent and why.

## 3. Quirks

Behavior that is not obvious from the command list: deaf periods, slow operations with their durations, values the
device does not report, firmware bugs and their workarounds.

## 4. Schema

| Id | Type, unit | Range / choices | Access | shapes_data | Tag | Read / set | Status |
| --- | --- | --- | --- | --- | --- | --- | --- |

Every function of the device has a row; the Status column says whether it is implemented and, where it is not, why.

## 5. Tests

Recordings, hardware tests, what the bench provides for this device.
