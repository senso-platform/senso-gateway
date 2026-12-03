-- Reference schema. The same migration is embedded in SqliteDeviceRepository.cpp.
PRAGMA foreign_keys = ON;
CREATE TABLE IF NOT EXISTS devices (
    iot_id TEXT PRIMARY KEY,
    device_uid TEXT NOT NULL UNIQUE,
    type TEXT NOT NULL,
    protocol TEXT NOT NULL,
    owner TEXT NOT NULL,
    access_key_hash TEXT NOT NULL,
    state TEXT NOT NULL CHECK(state IN ('ACTIVE','SUSPENDED','BLOCKED','DELETED')),
    registered_at TEXT NOT NULL,
    last_connected_at TEXT,
    state_changed_at TEXT NOT NULL,
    state_change_reason TEXT NOT NULL DEFAULT ''
);
CREATE INDEX IF NOT EXISTS idx_devices_state ON devices(state);
CREATE TABLE IF NOT EXISTS device_events (
    id INTEGER PRIMARY KEY AUTOINCREMENT,
    iot_id TEXT,
    device_uid TEXT,
    operation TEXT NOT NULL,
    previous_state TEXT,
    new_state TEXT,
    reason TEXT NOT NULL DEFAULT '',
    actor TEXT NOT NULL,
    result TEXT NOT NULL,
    created_at TEXT NOT NULL,
    FOREIGN KEY(iot_id) REFERENCES devices(iot_id)
);
CREATE INDEX IF NOT EXISTS idx_events_iot_id ON device_events(iot_id);
PRAGMA user_version = 1;
