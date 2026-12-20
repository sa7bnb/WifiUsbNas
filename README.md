# WiFi-USB NAS för LilyGo T-Dongle S3

Gör en LilyGo T-Dongle S3 till ett trådlöst USB-minne och en liten NAS. SD-kortet i stickan syns som ett vanligt USB-minne i datorn eller maskinen den sitter i, och samma kort går samtidigt att nå över wifi, både som nätverksenhet (WebDAV) och via en webbsida.

Utvecklad av SA7BNB, A. Isaksson 2026.

![Filsidan](docs/img/filer.png)

## Funktioner

- **USB-minne:** SD-kortet visas som USB-masslagring för värddatorn.
- **Nätverksenhet:** kortet delas över wifi med WebDAV och kan anslutas med enhetsbokstav i Windows.
- **Webbgränssnitt:** bläddra, ladda upp (även dra och släpp), ladda ner, radera och skapa mappar. Fungerar på mobil och har mörkt läge.
- **Flera wifi-nät:** upp till 6 sparade nät. Stickan ansluter till det starkaste som finns inom räckhåll.
- **Egen accesspunkt:** startas automatiskt när inget sparat nät hittas, så att stickan alltid går att nå.
- **Admin-skydd:** inställningarna kräver alltid inloggning. Filerna kan också låsas.
- **Skärm och lysdiod:** startanimation, IP-adress och läge visas på den inbyggda skärmen.

| Inställningar | Mobil, mörkt läge | Skärmen vid start |
|---|---|---|
| ![Inställningar](docs/img/installningar.png) | ![Mobil](docs/img/mobil.png) | ![Startanimation](docs/img/startanimation.gif) |

## Det här behövs

- LilyGo T-Dongle S3 (versionen med skärm)
- microSD-kort formaterat som FAT32 (exFAT stöds inte)
- Arduino IDE 2 med esp32-kärnan 3.3 eller nyare
- Biblioteket **Adafruit ST7735 and ST7789 Library** (Adafruit GFX och Adafruit BusIO följer med)

## Installation

1. Ladda ner mappen `WifiUsbNas` och öppna `WifiUsbNas.ino` i Arduino IDE.
2. Välj följande under **Tools**:

   | Inställning | Värde |
   |---|---|
   | Board | ESP32S3 Dev Module |
   | USB Mode | USB-OTG (TinyUSB) |
   | USB CDC On Boot | Disabled |
   | Flash Size | 16MB (128Mb) |
   | Partition Scheme | 16M Flash (3MB APP/9.9MB FATFS) |
   | PSRAM | Disabled |

3. Håll in knappen på stickan medan du sätter i den, så att en port dyker upp.
4. Ladda upp skissen, och dra sedan ur och sätt i stickan igen.

## Första start

1. Anslut till wifi-nätet `WiFi-USB-xxxx` med nyckeln `wifiusb123`.
2. Öppna `http://192.168.4.1/_sys/settings` och logga in som `admin` med lösenordet `admin123`.
3. Lägg till dina wifi-nät.
4. Byt admin-lösenordet och nyckeln till accesspunkten. Standardvärdena står här i klartext och ska inte lämnas kvar.

## Användning

| Sätt | Adress |
|---|---|
| Webbsida | `http://wifiusb.local/` eller IP-adressen som visas på skärmen |
| Nätverksenhet i Windows | `net use Z: http://<ip-adress>/` |
| USB-minne | Sätt stickan i datorn eller maskinen |

**Knappen:** håll in cirka 2 sekunder för att tvinga igång accesspunkten. Håll in cirka 12 sekunder för att återställa admin-lösenordet till standard.

**Lysdioden:** grön betyder normal drift, blå att nätverket skriver till kortet, gul att bara den egna accesspunkten är igång och röd att SD-kort saknas.

## Bra att veta

- När något skrivs via nätverket kopplas USB-minnet tillfälligt bort från värddatorn i några sekunder och kommer sedan tillbaka med de nya filerna. Det är nödvändigt, eftersom två system inte får skriva till samma FAT-filsystem samtidigt.
- Skriver värddatorn till kortet nekas nätverksskrivning tills den varit tyst i 1,5 sekunder.
- USB-sidan kan skrivskyddas i inställningarna. Det är säkrast när stickan sitter i en maskin som bara ska läsa.
- Windows tillåter som standard inte lösenord över okrypterad WebDAV. Nätverksenheten i Windows fungerar därför enklast när filerna inte kräver inloggning.
- Trafiken är okrypterad (HTTP). Använd stickan på nät du litar på.
- USB-porten är full speed, så räkna med runt 1 MB/s som bäst.

Fullständig beskrivning finns i [dokumentationen](docs/WifiUsbNas-dokumentation.pdf).

## Mappar

```
WifiUsbNas/WifiUsbNas.ino            Skissen
docs/WifiUsbNas-dokumentation.pdf    Dokumentation
docs/img/                            Bilder
```
