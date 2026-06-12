# Copilot Billing Monitor

A cyberpunk desk gadget that displays your GitHub Copilot AI Credits usage on an ESP8266 + 1.54" IPS screen, powered by a lightweight Go proxy service.

![demo](docs/demo.jpg)

## Features

- **Cyberpunk PCB-trace UI** — hexagonal frames, circuit traces, glowing nodes on a pure black background
- **H5 Captive Portal** — WiFi provisioning via phone, no code changes needed
- **Monthly + Daily billing** — credits consumed and USD amount at a glance
- **Lightweight Go proxy** — ~6MB Docker image, 10MB RAM, caches GitHub API responses
- **5-minute auto-refresh** with WiFi Light Sleep for power saving

## Architecture

```mermaid
flowchart LR
    A[GitHub Billing API] -- "HTTPS (5min)" --> B[Go Proxy]
    B -- cache --> C[(Memory)]
    C -- "HTTP JSON (5min)" --> D[ESP8266]
    D -- SPI --> E[ST7789 Display]
```

**Why a proxy?** ESP8266 cannot handle HTTPS/TLS. The Go service caches GitHub API responses and serves minimal JSON over plain HTTP.

## Hardware

| Component | Spec |
|-----------|------|
| MCU | ESP8266EX |
| Display | ST7789 240×240 1.54" IPS |
| USB-Serial | CH340C (USB-C) |
| Power | AMS1117-3.3 (5V → 3.3V) |
| Board | FuBoTV_V3.x (or compatible ESP8266 + ST7789) |

### GPIO Mapping

| Signal | GPIO | Note |
|--------|------|------|
| DC | 0 | |
| RES | 2 | |
| BL | 5 | LOW active (AO3401 PMOS driver) |
| MOSI | 13 | HSPI |
| SCK | 14 | HSPI |
| CS | -1 | Not connected (display always selected) |

## Quick Start

### 1. Create a GitHub Token

Create a **Fine-grained PAT** at https://github.com/settings/personal-access-tokens/new:

- **Resource owner**: Your organization
- **Repository access**: No repositories needed
- **Permissions** → Organization permissions → `Administration: Read`

### 2. Deploy the Proxy

```bash
cd copilot-billing-proxy
cp .env.example .env
# Edit .env: set GITHUB_TOKEN and GITHUB_ORG
docker compose up -d
```

Or use the pre-built image directly:

```bash
docker run -d --name copilot-billing-proxy \
  -e GITHUB_TOKEN=your_pat_here \
  -e GITHUB_ORG=your_org \
  -p 8080:8080 \
  addozhang/copilot-billing-proxy:latest
```

Verify it works:

```bash
curl http://localhost:8080/billing
```

### 3. Flash the Firmware

Prerequisites: [PlatformIO CLI](https://docs.platformio.org/en/latest/core/installation.html)

```bash
cd firmware
# Edit platformio.ini: set upload_port to your serial port
pio run -t upload
```

### 4. Configure WiFi

1. Power on the board → enters AP mode automatically (first boot)
2. Connect your phone to WiFi **"FuBo-Copilot"** (password: `12345678`)
3. Captive portal opens — select your WiFi network
4. Enter WiFi password and set the proxy API URL (e.g. `http://192.168.1.100:8080/billing`)
5. Device connects, fetches data, and displays the cyberpunk UI

## Configuration

### Proxy Environment Variables

| Variable | Default | Description |
|----------|---------|-------------|
| `GITHUB_TOKEN` | *(required)* | GitHub Personal Access Token |
| `GITHUB_ORG` | — | Organization name (use this OR `GITHUB_USER`) |
| `GITHUB_USER` | — | Username for personal billing |
| `CACHE_TTL` | `300` | Cache duration in seconds |
| `PORT` | `8080` | HTTP listen port |

### API Response Format

`GET /billing`

```json
{
  "month": {
    "gross": 95120.74,
    "included": 12000,
    "additional": 83120.74,
    "amount": 831.20
  },
  "today": {
    "gross": 2834.50,
    "included": 0,
    "additional": 2834.50,
    "amount": 28.34
  },
  "updated": "2026-06-12T06:21:27Z"
}
```

| Field | Description |
|-------|-------------|
| `gross` | Total credits consumed |
| `included` | Credits covered by plan allowance |
| `additional` | Credits beyond allowance (billed) |
| `amount` | USD cost (1 credit = $0.01) |

### Health Check

`GET /health` → `{"status":"ok"}`

## Project Structure

```
├── copilot-billing-proxy/    # Go proxy service
│   ├── main.go
│   ├── Dockerfile
│   ├── docker-compose.yml
│   └── .env.example
├── firmware/                  # ESP8266 PlatformIO project
│   ├── src/main.cpp
│   └── platformio.ini
└── README.md
```

## License

MIT
