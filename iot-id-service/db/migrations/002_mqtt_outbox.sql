-- Applied automatically by SqliteDeviceRepository during startup (v1 -> v2).
BEGIN IMMEDIATE;
CREATE TABLE IF NOT EXISTS mqtt_outbox (
    id INTEGER PRIMARY KEY AUTOINCREMENT,
    iot_id TEXT NOT NULL REFERENCES devices(iot_id),
    payload BLOB NOT NULL,
    created_at TEXT NOT NULL
);
CREATE INDEX IF NOT EXISTS idx_mqtt_outbox_iot_id ON mqtt_outbox(iot_id);
PRAGMA user_version=2;
COMMIT;
