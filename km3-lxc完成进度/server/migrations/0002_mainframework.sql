-- Additive M3 framework only. Keep 0001 byte-for-byte for checksum integrity.
CREATE TABLE IF NOT EXISTS user_public_keys (
    user_id BIGINT NOT NULL REFERENCES users(id) ON DELETE CASCADE,
    key_id VARCHAR(64) NOT NULL,
    spki_der_base64 TEXT NOT NULL,
    attestation JSONB NOT NULL DEFAULT '[]',
    trusted BOOLEAN NOT NULL DEFAULT FALSE CHECK (trusted = FALSE),
    created_at TIMESTAMPTZ NOT NULL DEFAULT NOW(),
    PRIMARY KEY(user_id,key_id)
);
CREATE TABLE IF NOT EXISTS user_device_access (
    user_id BIGINT NOT NULL REFERENCES users(id) ON DELETE CASCADE,
    device_id VARCHAR(50) NOT NULL REFERENCES devices(device_id) ON DELETE CASCADE,
    scope VARCHAR(20) NOT NULL CHECK(scope IN ('view','control','estop')),
    PRIMARY KEY(user_id,device_id,scope)
);
ALTER TABLE devices ADD COLUMN IF NOT EXISTS state_json JSONB NOT NULL DEFAULT '{}';
ALTER TABLE devices ADD COLUMN IF NOT EXISTS capabilities_json JSONB NOT NULL DEFAULT '[]';
ALTER TABLE device_commands ADD COLUMN IF NOT EXISTS signed_envelope TEXT;
ALTER TABLE device_commands ADD COLUMN IF NOT EXISTS attempts INTEGER NOT NULL DEFAULT 0;
ALTER TABLE device_commands ADD COLUMN IF NOT EXISTS result_received_at TIMESTAMPTZ;
CREATE TABLE IF NOT EXISTS command_attempts (
    command_id UUID NOT NULL REFERENCES device_commands(command_id),
    attempt INTEGER NOT NULL CHECK(attempt>0),
    source VARCHAR(40) NOT NULL,
    sent_at TIMESTAMPTZ NOT NULL DEFAULT NOW(),
    ack_accepted BOOLEAN,
    acked_at TIMESTAMPTZ,
    error_code VARCHAR(80),
    error_message TEXT,
    PRIMARY KEY(command_id,attempt),
    UNIQUE(command_id,source)
);
CREATE TABLE IF NOT EXISTS readiness_probe (
    id SMALLINT PRIMARY KEY CHECK(id=1),
    checked_at TIMESTAMPTZ NOT NULL
);
