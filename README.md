# Victron WiFi-brygga

En ESP32 läser Victron-enheter via Bluetooth (Instant Readout) och skickar värdena över WiFi
till en Cerbo GX. Varje enhet blir en egen rad i Cerbons enhetslista och syns även i VRM,
MQTT och Node-RED. Enheterna kan bara läsas, inte styras.

    Victron --Bluetooth--> ESP32 --WiFi, UDP 18550--> dbus-victron-wifi på Cerbon --> enhetslistan

## Installera

**1. ESP32.** Öppna https://espressif.github.io/esptool-js/ i Chrome, anslut kortet med USB,
tryck Connect och välj porten. Skriv adressen `0x0`, välj filen för ditt kort och tryck Program.
Dra ur och sätt i USB-kabeln när det är klart.

| Kort | Fil |
|---|---|
| ESP32-C3 Super Mini | `Victron-brygga-1.3.3-ESP32-C3.bin` |
| ESP32 DevKit (WROOM-32) | `Victron-brygga-1.1.0-ESP32.bin` |
| ESP32-S3 (XIAO, Freenove) | `Victron-brygga-1.1.0-ESP32-S3.bin` |

Svarar inte kortet: håll in BOOT medan du sätter i USB-kabeln, släpp, och försök igen.

**2. Cerbon.** Lägg `venus-runtime.tar.gz` och `venus-data.tar.gz` direkt på ett USB-minne (FAT32,
inte i en mapp, packa inte upp filerna). Sätt minnet i Cerbon.

- Venus OS 3.70 eller senare installerar direkt, utan omstart. Vänta en minut. Visar bryggans
  sida att Cerbon är ansluten är det klart.
- Händer inget: starta om Cerbon med minnet kvar och vänta två minuter.

Ta sedan ur minnet.

**Husversionen (bara DC-DC).** För en Cerbo som styr ett ESS. Den släpper bara igenom Orion-Tr Smart
och Orion XS, och lägger alltid in dem som DC-DC. Den klassen använder inte Cerbons systemberäkning.
I ett simulerat ESS (`test/test_ess_dbus.py`) ändrades inget av 261 värden. Den fulla versionen
sänkte däremot MultiPlus laddgräns från 40 A till 0 A i samma test. **Lägg inte den fulla versionen
på en Cerbo med ESS**, om inte enheterna verkligen sitter på ESS-batteriet.

Spärren är filen `/data/victron-wifi/dcdc-only`.

**3. WiFi.** Anslut telefonen till nätet `Victron-Bridge`, lösenord `victron123`, och öppna
http://192.168.4.1. Välj samma WiFi som Cerbon använder.

**4. Enheter.** Öppna enheten i VictronConnect, gå till Produktinfo, slå på Instant readout via
Bluetooth och tryck på Visa. Ta en skärmdump av rutan. Gör likadant med varje enhet. Öppna sedan
http://victronbridge.local på det vanliga nätet, tryck på Välj skärmdumpar och välj alla bilderna.
På dator går det också att släppa bilderna på sidan eller klistra in dem. Det går även att
klistra in nyckeln för hand.

Bilderna läses i webbläsaren, skickas ingenstans och behöver inget internet. Bryggan provar
nyckeln mot det enheten sänder innan den läggs till.

**Uppdatera från en äldre version.** Öppna bryggans sida, Inställningar, Uppdatera bryggan, och
välj filen `...-uppdatering.bin` för ditt kort. Inställningarna ligger kvar.
Från version 1.3.2 heter inställningsnätet `Victron-Bridge` och sidan nås på
http://victronbridge.local (tidigare `Victron-brygga` och victronbrygga.local). WiFi-inställningen
och enheterna ligger kvar efter uppdateringen.
Från version 1.3.3 är bryggans sida på engelska. Uppe till höger kan du välja svenska; valet sparas
i telefonen eller datorn.

**Uppdatering från GitHub (från version 1.3.4).** När bryggan är ansluten till ett WiFi med internet
kollar den vid varje start om det finns en nyare version på
https://github.com/affe304/victron-wifi-bridge/releases. Finns det en står det överst på sidan, och under
Inställningar, Uppdatera bryggan, kommer knappen Installera. Där finns också Sök efter uppdatering.
Under WiFi högst upp visar sidan om bryggan har internet. Bryggans eget nät `Victron-Bridge` har aldrig
internet. Bryggan pratar bara med GitHub direkt efter en start, innan Bluetooth slås på, eftersom C3:an
annars inte har minne nog för den krypterade anslutningen. Sök efter uppdatering och Installera startar
därför om bryggan.

Varje gång en ny version läggs i repot bygger GitHub Actions den och lägger upp filerna som en release:
`victron-bridge-<kort>-update.bin` (det bryggan hämtar), `victron-bridge-<kort>-full.bin` (för ett nytt
kort, flashas på 0x0), `cerbo-new.zip` och `cerbo-house-dcdc-only.zip` (packa upp på USB-minnet).
Versionen står i `firmware/src/fw_version.h`; en release görs bara när den höjs.

## NMEA 2000 (från version 1.2.0)

Bryggan kan också skicka värdena på båtens NMEA 2000-nät, med eller utan Cerbo. Avstängt från början:
Inställningar, NMEA 2000 på bryggans sida. Kräver ett CAN-kort för 3,3 V, till exempel Adafruit CAN Pal
(TJA1051T/3). Billiga SN65HVD230-kort har ofta kopierade kretsar som tar emot men inte kan sända
(bussfel, "bus off"); så var det med Hailege-korten.

| CAN-kortet | ESP32-C3 Super Mini | ESP32 DevKit | ESP32-S3 |
|---|---|---|---|
| CTX | GPIO4 | GPIO17 | GPIO5 |
| CRX | GPIO3 | GPIO16 | GPIO6 |
| 3V3, GND | 3V3, GND | 3V3, GND | 3V3, GND |
| CANH | vit ledare i N2K-kabeln | | |
| CANL | blå ledare | | |

- Matning från nätet: röd (12 V) via en säkring på 0,5–1 A till en 12→5 V-omvandlare (buck), dess 5 V till
  ESP:ns 5V-stift. Svart till omvandlarens och ESP:ns GND. 12 V får **aldrig** gå direkt till ESP:n eller
  CAN-kortet. Bryggan anger LEN 3 (150 mA).
- C3 Super Mini saknar ofta diod mellan USB och 5V-stiftet: ha inte USB-kabeln och omvandlaren inkopplade
  samtidigt.
- Många CAN-kort har ett 120 ohms motstånd. Ta bort det: nätet har redan sina två avslutningar.
- Varje enhet får ett eget instansnummer från 0 och uppåt (från version 1.3.12; tidigare från 10), som kan
  ändras under Ändra. Raymarine Axiom visar batterierna efter instans: 0 blir Batteri 1, 1 Batteri 2.
  Instans 10 syns inte där. Har motorerna redan 0 och 1, välj lediga nummer.
- Axiom listar bara det som anmäls som batteri. En SmartShunt inställd som DC-mätare skickas som
  likströmskälla (omvandlare, sol, vind eller generator efter dess läge).
- En inverter skickar bara batterispänningen. Ingångsspänningen på Orion skickas inte.
- Har Cerbon "NMEA2000-out" påslaget på samma nät kan samma enhet komma två gånger. Välj en av dem.

**Fabriksåterställning (från version 1.3.12).** Inställningar, Fabriksåterställning på sidan, eller tryck
på BOOT-knappen 5 gånger inom 5 sekunder medan bryggan går. Allt raderas: WiFi, Cerbons adress, enheter
med nycklar och NMEA 2000-inställningarna. Sedan öppnar bryggan sitt eget nät `Victron-Bridge`.

**Meddelanden som bryggan kan skicka.** Från version 1.3.0 visas listan på bryggans sida, med vilka av
dina enheter som ger varje meddelande. Den syns även när NMEA 2000 är avstängt.

| PGN | Namn | Innehåll | Kommer från |
|---|---|---|---|
| 127508 | Battery Status | Spänning, ström, temperatur | Alla enheter |
| 127506 | DC Detailed Status | Laddnivå, återstående tid, typ av källa | Batterimonitor, batteri, sol, DC-DC, laddare |
| 127507 | Charger Status | Laddläge | Sol, DC-DC, laddare |

Dessutom nätets vanliga meddelanden: 60928, 126464, 126993, 126996 och 126998.
Nya meddelanden läggs till i tabellen `PGNS` i `firmware/src/n2k_map.cpp`.

## Enhetstyper

| Instant Readout | På Cerbon |
|---|---|
| SmartShunt, BMV-712 | Batterimonitor (eller DC-mätare, om den är inställd så) |
| SmartSolar, BlueSolar med Bluetooth | Solcellsregulator |
| Orion XS | Laddare (alternator), i strömförsörjningsläge DC/DC |
| Orion-Tr Smart | DC/DC, bara spänning, den mäter ingen ström |
| Blue Smart-laddare | AC-laddare |
| smallBMS NG, VE.Bus BMS NG, Lynx Smart BMS NG | Batteri |
| Smart Lithium | Batteri |
| Phoenix Smart-inverter | Inverter |

BatteryProtect, MultiPlus och Inverter/Multi RS visas inte.

## Bra att veta

- Lägg inte till en enhet som redan är kopplad till Cerbon med kabel. Den räknas då två gånger.
- Finns det flera batterier: välj rätt batterimonitor i Cerbons systeminställningar.
- Utan ny data i 60 sekunder töms värdena, efter 10 minuter försvinner enheten ur listan.
- Läser Cerbon redan enheten själv via Bluetooth lämnar drivrutinen den i fred.
- Data skickas okrypterat på det egna nätet. Krypteringsnycklarna lämnar aldrig bryggan.
- Byter du PIN-kod på en Victron-enhet får den också en ny krypteringsnyckel.

## Felsökning på Cerbon

    tail -F /var/log/dbus-victron-wifi/current | tai64nlocal
    svstat /service/dbus-victron-wifi
    sh /data/victron-wifi/uninstall.sh      # avinstallera

## Bygga och testa

    cd firmware && pio run                  # .pio/build/esp32/firmware.bin = uppdateringsfil
    python3 firmware/web/build_web.py       # efter ändringar i firmware/web
    test/test_n2k.cpp                       # byggs mot NMEA2000-biblioteket, se filen
    cerbo/build.sh <mapp> [dcdc-only]
    python3 test/test_decode.py             # avkodaren mot riktiga BLE-paket (g++, libcrypto)
    python3 test/test_driver.py <localsettings>   # drivrutinen på en egen D-Bus
    python3 test/test_ess_dbus.py <localsettings> <dbus-systemcalc-py> dcdc-only   # i ett ESS

    python3 test/test_screenshot.py <skärmdump> <mapp med Roboto>   # läsa nycklar ur bilder
    g++ -std=c++17 -O2 test/test_key_match.cpp firmware/src/key_match.cpp firmware/src/victron_ble.cpp -lcrypto

`tools/ocr` tränar teckenläsaren (`train.py` ritar text med @fontsource-typsnitt, `fit.py` tränar).
`<localsettings>` är en klon av https://github.com/victronenergy/localsettings.

## Tack till

Timo Lappalainens NMEA2000-bibliotek (MIT). CAN-drivrutinen kommer från affe304/n2k-kalibrator-app.

Victron Energy (velib_python, MIT), keshavdv/victron-ble (testpaket och produktnamn, public
domain), MiSaren/venus-os-victron-ble (hur Bluetooth-enheter läggs på Venus OS, MIT).
