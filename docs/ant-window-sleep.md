# ANT+ receive windows

This is experimental firmware for the ESP32-S3. The existing startup guard remains in place after watchdog resets during radio bring-up. A remembered ANT+ sensor alone cannot start the radio on boot.

## Operation

With a remembered sensor, use `ant hold on` to run the receiver. Close the sensor list and stop manual scanning. Continuous reception acquires the sensors. After three distinct good slots for each open sensor, the BLE task can stop the passive scan until the earliest expected transmission. A pending search, pairing action, diagnostic tap, BLE hunt or transfer in progress keeps the scan available.

The MAC uses the received timestamp plus the sensor period for its next prediction. The firmware budgets at least 12.5 ms for the scan interval and 8 ms for wake and restart. It subtracts cancellation time and keeps the scanner running across overlapping windows or gaps shorter than 12 ms. The 1 ms controller abort timer stays active until scan cancellation finishes. It resumes before the scanner starts again. A dedicated power lock protects active windows. USB power, a busy panel, GPS or other existing guards can still prevent light sleep.

A missed slot doubles the tracking tolerance up to a quarter period. Three consecutive misses return the scanner to continuous operation until three good slots arrive. After about two seconds of loss the MAC searches for the learned device again. Scan errors and three consecutive late restarts latch a fallback until rearmed. Watchdog restart failure shuts down the hook first.

The build applies the retry timing fix and a longer idle task wait to private build copies of esp32-ant. The sibling checkout remains untouched. Run `python3 tools/power_test/ant_windows.py` to exercise its virtual radio suite and the firmware's timing and fault handling. The optional argument is the esp32-ant checkout path.

## Checking phone connectivity during discovery

Keep Bluetooth CRC checking enabled across ANT+ windows. The receiver-test format delivers ANT+ frames for software validation with this setting. Disabling CRC changes a controller register shared with the phone link. The console command `ant crc keep` restores the normal setting after an explicit bench override.

Open Sensors in the companion app with a sensor awake. Leave the list open for at least a minute, then stop and restart discovery. Avoid using `scan on` or `scan off` during this test because these commands change the same scan flag as the app.

- Check `bleinterval` for a stable `phone_id` and `hello=1` on the current app protocol. A bonded phone can remain connected without an active app session.
- Check for `link: sensor scan start` and `link: sensor list` when the row count or send status changes. A queued list still needs confirmation on the phone.
- During discovery the radio alternates between Bluetooth and ANT+ every five seconds. Check `ant` for `crc kept ON` during an ANT+ turn and increasing frame counts. Use `sensors` to distinguish real device IDs from proximity search actions.

## On-device comparison

1. With the same active sensors, use `ant sleep off` for continuous scanning, then `ant sleep on` for scheduled scanning. This setting lasts until reboot and defaults to on. Use `ant` to check status. The test requires the connected-sensor sleep profile and the retained crystal.
2. For each run, disconnect USB power, keep GPS, phone, dashboard and lighting conditions consistent and record the same duration. Ignore the USB grace period and acquisition. Check at least two complete one-minute intervals per condition. Include a dropout and resume.
3. Compare deltas of `ant slots` and per-sensor `ant slot` counters with the same intervals in the PM and battery logs. `wait_ms` counts time waiting with scanning stopped. Use the PM log for actual sleep and battery measurements for energy. Check misses, late restarts and search returns before drawing conclusions from current alone.
4. Use `ant hold off` to finish. Close manual scans and pairing searches too.
