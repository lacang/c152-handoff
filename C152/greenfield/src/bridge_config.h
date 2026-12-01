#pragma once

// Public deployment settings only. The actual host and CA bundle are filled
// after Hermes provisions the existing HTTPS route. No Wi-Fi or device token
// is compiled into the firmware; those are provisioned to NVS over USB.
#define C152_BRIDGE_HOST "bridge.example.invalid"
#define C152_BRIDGE_PORT 443
#define C152_BRIDGE_PATH "/c152/v1/stream"
#define C152_DEVICE_ID "c152-main"

// Put the PEM CA certificate chain here after the WSS host is known.
// Example: #define C152_TLS_CA_CERT R"PEM(-----BEGIN CERTIFICATE----- ... )PEM"
#define C152_TLS_CA_CERT ""
