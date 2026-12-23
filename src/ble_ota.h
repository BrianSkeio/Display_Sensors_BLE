#ifndef BLE_OTA_H_
#define BLE_OTA_H_

/* Enable Bluetooth and start connectable advertising (for MCUmgr OTA).
 * Advertising is restarted automatically after a disconnect.
 * Returns 0 on success, negative errno on failure. */
int ble_ota_init(void);

#endif /* BLE_OTA_H_ */
