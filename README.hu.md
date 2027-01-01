# AOG-TaskController 🚜

[English](readme.md) · **Magyar** · [Русский](README.ru.md)

Ez egy kísérleti projekt: ISOBUS-os munkagép szakaszait vezérli az AgOpenGPS segítségével. Az [AgIsoStack++](https://github.com/Open-Agriculture/AgIsoStack-plus-plus) könyvtárra épül.

Az AOG-TaskController saját eszközként csatlakozik az ISOBUS-hoz, és átveszi a feladatvezérlő (Task Controller, TC) szerepét. A terminál beépített TC-jét (szakaszvezérlését) a terminál saját beállításai között kapcsolod ki. A terminál a buszon marad virtuális terminálként (VT), így a munkagép kezelőképernyői ugyanúgy működnek, mint eddig.

![ISOBUS + AgOpenGPS: a TC lecserélése](resources/isobus_agopen_tc_en.svg)

## Dokumentáció

- [docs/LINUX_DAEMON.md](docs/LINUX_DAEMON.md) — az AOG-TaskController futtatása képernyő nélküli Linux-szolgáltatásként (Raspberry Pi, x86-os egykártyás gépek, általános Linux). Telepítés, systemd, CAN beállítása, hibakeresés.
- [docs/PROTOCOL.md](docs/PROTOCOL.md) — az UDP-protokoll leírása, PGN-lista, beállítások és parancssor, ISOBUS-áttekintés, valamint Python és C# mintakliensek. Ezt olvasd el, ha AgIO-, AgValonia- vagy más külső klienst írsz.

## Hogyan futtasd a projektet

Ha telepítetted az AOG-TaskController kívánt kiadását, közvetlenül az AgOpenGPS-ből indíthatod:

1. Kapcsold ki a Task Controllert (szakaszvezérlést) az ISOBUS-terminálodon, hogy a munkagép helyette az AOG-TaskControllerhez csatlakozzon. Hogy hol találod ezt a beállítást, az a termináltól függ.
2. Nyisd meg az AgIO-t.
3. Menj a `Settings` (beállítások) fülre.
4. Kattints az `ISOBUS` fülre.
5. Válaszd ki a használni kívánt CAN-adaptert és csatornát.
6. Kattints a `connect` (csatlakozás) gombra.

![útmutató](resources/agopengps-howto.png)

## Támogatott CAN-adapterek

Az AgIO így adja át az adaptert és a csatornát az AOG-TaskControllernek: `--can_adapter=<name> --can_channel=<channel>`. Az AOG-TaskControllert kézzel is elindíthatod ezekkel a kapcsolókkal.

| `--can_adapter` | Hardver | `--can_channel` | Platformok |
| --- | --- | --- | --- |
| `peak-pcan` | PEAK-System PCAN-USB | Csatornaszám, 1-től 16-ig | Windows |
| `innomaker-usb2can` | InnoMaker USB2CAN | Csatornaszám, 1-től 2-ig | Windows |
| `rusoku-toucan` | Rusoku TouCAN | Csatornaszám | Windows |
| `sys-tec-usb2can` | SYS TEC USB-CANmodul | Csatornaszám | Windows |
| `candlelight` (vagy `gs_usb`) | candleLight / gs_usb firmware-es adapterek | Az adapter sorszáma, 1 = az elsőként megtalált | Windows |
| `proemion` | Proemion CANlink Wi-Fi-s CAN-eszközök | Az eszköz IP-címe vagy hosztneve, opcionálisan `:port` végződéssel | Windows, Linux |
| `kvaser` | Kvaser CAN-interfészek, a Kvaser illesztőprogram CANlib könyvtárán keresztül | Csatornaszám, 1 = a CANlib 0. csatornája. A Kvaser illesztőprogramnak telepítve kell lennie. | Windows (Linuxon használd a `socketcan` adaptert) |
| `socketcan` | Bármilyen SocketCAN-interfész | Az interfész neve, alapértelmezés: `can0` | Linux |

### Proemion CANlink

A `proemion` adapter TCP-n keresztül beszél a Proemion CANlink eszközzel, ezért nem kell hozzá illesztőprogram a PC-n. A PC-nek és az eszköznek ugyanazon a hálózaton kell lennie, például az eszköz saját Wi-Fi-jén.

- A `--can_channel` az eszköz IP-címe vagy hosztneve, például `192.168.1.1`. Ha nem adsz meg portot, a 30000-es portot használja. Más portot kettőspont után írhatsz, például `192.168.1.1:30002`.
- Csatlakozáskor az AOG-TaskController 250 kbit/s-re állítja az eszköz CAN-buszát, ez az ISOBUS bitsebessége.

```bash
AOG-TaskController --can_adapter=proemion --can_channel=192.168.1.1
```

### Virtuális terminál ugyanazon a számítógépen

Ezeknek az adaptereknek a többségét egyszerre csak egy program tudja megnyitni. Az AOG-TaskController megosztja az adapterét egy ugyanazon a számítógépen futó virtuális terminállal (VT), például az AgOpenWebben lévővel, amely a munkagép saját képernyőjét mutatja. A terminál a `127.0.0.1:2323` címre csatlakozik, és ott küldi és fogadja az összes CAN-keretet, az [AOW link](https://github.com/chriskinal/SharpIsoTerm/blob/main/docs/TRANSPORT.md) protokollal. Nincs mit beállítani. A port a hálózatról nem érhető el. `socketcan` esetén erre nincs szükség, mert ugyanazt az interfészt több program is használhatja.

## Hibajegy beküldése

Nyisd meg a %APPDATA% mappát az Intézőben.
Tömörítsd be az összes mappát (néha szükségünk van az almappákban lévő ddop-ra) és a naplófájlokat.
Csatold őket a hibajegyhez.

## Hogyan készíts telepítőcsomagot

A csomag elkészítéséhez ezeknek az eszközöknek telepítve kell lenniük:

- [CMake](https://cmake.org/download/)
- [C++ build tools](https://visualstudio.microsoft.com/visual-cpp-build-tools/)

Ezután futtasd a következő parancsokat:

```bash
mkdir build
cmake -S . -B build -DBUILD_EXAMPLES=OFF -DCMAKE_POLICY_VERSION_MINIMUM="3.16" -DBUILD_TESTING=OFF -Wno-dev
cmake --build build --config Release --target package
```

A telepítő a `build` mappában készül el.

## Konfiguráció

Az AOG-TaskController a beállításait egy `settings.json` fájlból olvassa, amely itt található:

- **Windows:** `%APPDATA%\AOG-TaskController\settings.json`
- **Linux:** `$XDG_CONFIG_HOME/AOG-TaskController/settings.json`, vagy `~/.config/AOG-TaskController/settings.json`
- **macOS:** `~/Library/Application Support/AOG-TaskController/settings.json`

### Elérhető beállítások

| Kulcs | Típus | Alapértelmezés | Leírás |
|---|---|---|---|
| `subnet` | `int[3]` | `[192, 168, 5]` | LAN-előtag: ez alapján választja ki az AOG felé néző hálózati kártyát és a broadcast címet. |
| `tecuEnabled` | `bool` | `true` | Bekapcsolja a belső traktor-ECU-t (TECU). Kapcsold ki, ha a traktornak már van TECU-ja. A VT-ről végzett módosítás újraindítás után lép életbe. |
| `nmeaSendEnabled` | `bool` | `true` | Bekapcsolja a ciklikus NMEA2000 COG/SOG küldést. A `tecuEnabled` is kell hozzá. |
| `aogHeartbeatEnabled` | `bool` | `true` | 100 ms-onként nulla szakaszt jelző életjelet küld, amikor nincs csatlakoztatott munkagép. A v6.8.2 beta 5 előtti AgOpenGPS-verziókhoz kapcsold ki. |
| `vtEnabled` | `bool` | `true` | Bekapcsolja az ISOBUS virtuális terminál kezelőfelületét. |
| `sectionControlOnConnect` | `bool` | `true` | A munkagép csatlakozása után 2 s-mal bekapcsolja a szakaszvezérlést, mintha megnyomták volna az AOG SC gombját. |
| `sectionControlOnFieldOpen` | `bool` | `true` | Bekapcsolja a szakaszvezérlést, amikor az AOG megnyit egy táblát (új táblanév, PGN 0xF3; ha az AOG-verzió nem küld táblanevet, akkor amikor a szakaszállapotok, PGN 229, több mint 2 s szünet után indulnak), mintha megnyomták volna az AOG SC gombját. |
| `announceTcGeo` | `bool` | `false` | Pozícióalapú vezérlés nélkül jelenti be a TC-GEO-t (a TC version option 1. bitje, és TC-GEO a PGN 64654-ben, poligontérképek nélkül): a TC a RateControllertől kapott kijuttatási mennyiségeket küldi. Egyes munkagépek csak olyan TC-től fogadnak el kijuttatási mennyiséget, amelyik ezt bejelenti. Újraindítás után lép életbe. |
| `tcVersion` | `integer` | `3` | A Task Controller verziókódja `0` és `4` között; a `3` a Second Edition Draft. |
| `languageCode` | `string` | `"en"` | Az ISOBUS-on hirdetett kétbetűs nyelvkód. |
| `countryCode` | `string` | `"US"` | Az ISOBUS-on hirdetett kétbetűs országkód. Üres = nincs megadva. |
| `languageFormats` | `int[4]` | `[80, 3, 0, 0]` | A nyelvi üzenet (Language Command) 3–6. bájtja: tizedesjel és időformátum, dátumformátum, mértékegységek. |

A `languageCode`, a `countryCode` és a `languageFormats` értékét a program a csatlakoztatott VT-től veszi át, és elmenti, ha változik. Amit kézzel írsz be, az tehát csak addig marad meg, amíg egy másképp beállított VT nem csatlakozik.

### Példa: `settings.json`

```json
{
  "subnet": [192, 168, 5],
  "tecuEnabled": true,
  "nmeaSendEnabled": true,
  "aogHeartbeatEnabled": true,
  "vtEnabled": true,
  "tcVersion": 3,
  "languageCode": "en",
  "countryCode": "US",
  "languageFormats": [80, 3, 0, 0]
}
```

### Melyik virtuális terminállal működik

A VT objektumkészlete (object pool) be van építve a futtatható fájlba. Az eredetileg 480 pixeles adatmaszkra és 80 pixeles funkciógomb-feliratra (softkey designator) tervezett képet automatikusan a csatlakoztatott terminálhoz méretezi. Hat virtuális navigációs funkciógombot használ, csatlakoztatott RateController mellett hetet. Ha a VT-nek ennél kevesebb fizikai gombja van, tudnia kell lapozni a funkciógombokat. A legkisebb támogatott adatmaszk 400 pixeles: ennél kisebben egyes szövegek le vannak vágva.

Az alkalmazás naplózza az észlelt VT-verziót, a képernyőméretet, a funkciógombok méretét, valamint a virtuális és fizikai funkciógombok számát. Ha egy észlelt VT 30 másodpercen belül nem csatlakozik, ellenőrizd ezeket az értékeket, töröld a terminálon tárolt (gyorsítótárazott) objektumkészleteket, és próbáld újra.

## Feladatok importálása gazdaságirányító programból

Az AOG-TaskController be tudja venni a gazdaságirányító programod által exportált ISOXML feladatfájlt (a `TASKDATA` mappát). Utána a VT-n kiválasztod, hogy a munkád melyik feladathoz tartozik. A kész munkát fájlként még nem tudja visszaküldeni az irodának.

1. Exportáld a feladatokat ISOXML-ként, és csomagold ki az exportot, ha `.zip`.
2. Másold a `TASKDATA` mappát az `office/import/` mappába, a `settings.json` mellé. Windowson ez a `%APPDATA%\AOG-TaskController\office\import\`. Ezt a mappát az AOG-TaskController hozza létre, amikor fut. A teljes mappát másold, ne csak a benne lévő fájlokat.
3. Zárd be a táblát az AgOpenGPS-ben.
4. A VT-n nyisd meg a Task (feladat) menüt, és nyomd meg az Import (importálás) gombot. A gomb fölötti sor ekkor ezt írja ki: `Imported:` a feladatok számával, `Not imported:` az okkal, vagy `Already imported`, ha semmi sem változott benne.
5. Nyisd meg a táblát az AgOpenGPS-ben, és dolgozz a szokásos módon. Ha a fájlban van feladat ehhez a táblához, azt a VT eseményei és a kezdőlapja (Home) is kiírják. Nyomd meg a Task, majd a Task list (feladatlista) gombot, és válassz egyet.

Később is választhatsz: a tábla megnyitása óta végzett munka az összesítőivel együtt átkerül a feladatba. Ez addig lehetséges, amíg a tábla nyitva van, és a bezárása után is, amíg másik táblát nem nyitsz. Ha rosszul választottál, válassz másik feladatot. A „No office task” (nincs irodai feladat) újra kiveszi belőle a munkát. A listában elöl a nyitott tábla feladatai állnak, alattuk az összes többi. Ha legközelebb megnyitod a táblát, a feladat folytatódik, amíg meg nem nyomod a „Finish task” (feladat befejezése) gombot, vagy új fájlt nem importálsz.

Ha az Import gomb szürke, a fölötte lévő sor megmondja, miért: nyitva van egy tábla, vagy nem található `TASKDATA` mappa. A zip fájlt, az `office/import/` mappában lévő különálló fájlokat és a másik mappán belüli `TASKDATA` mappát figyelmen kívül hagyja.

Várd meg, amíg a másolás befejeződik, mielőtt megnyomod az Import gombot. Az AOG-TaskController nem veszi észre, ha egy térképfájl hiányzik vagy csonka, ezért a félbeszakadt másolatot úgy veheti be, ahogy van. Ha ez történik, másold át újra a teljes mappát.

A fájlokat azon a PC-n kell átmásolni, amelyiken az AOG-TaskController fut: a VT nem tud fájlokat megnyitni. Az új fájl leváltja az előzőt, és az AOG-TaskController egyiket sem törli soha. A korlátokat és az összes üzenetet a [docs/PROTOCOL.md](docs/PROTOCOL.md) „Task files” fejezetében találod.

## A Task Controller képességei

- **ISO 11783-10 verzió:** 2 (Second Edition)
- **Keretek maximális száma:** 1
- **Szakaszok maximális száma:** 64 (az egyedi szakaszokat és a zónaalapú vezérlést is támogatja)
- **Szakaszvezérlés:** Generation 1 (TC-SC), a DDI 160/161/290 támogatásával
- **Nyomvonalvezérlés (Track Control):** Level 1 — egyezteti a szintet a munkagéppel (DDI 505/506), és az AgOpenGPS Auto parancsával együtt be- és kikapcsolja a munkagép nyomvonalvezérlését (DDI 515)
- **Összesítők:** AgOpenGPS-táblánként gyűjti minden munkagép összesítőit, a tábla újbóli megnyitásakor visszaállítja őket, és ISOXML-ként exportálja a `settings.json` melletti `TASKDATA/TASKDATA.XML` fájlba. Olyan AgOpenGPS-verzió kell hozzá, amelyik elküldi a tábla nevét. Ha át akarod vinni a gazdaságirányító programba, zárd be a táblát, várj körülbelül 15 másodpercet a végleges összesítőkre, majd másold a teljes `TASKDATA` mappát egy pendrive gyökerébe

### A munkagépeknek küldött nyomvonaladatok

Minden olyan munkagép megkapja őket, amelynek az eszközleírása beállíthatóként jelöli meg az adott DDI-t.

- **GNSS-minőség (DDI 514):** az AgOpenGPS GPS fix minősége, 250 ms-onként.
- **Nyomvonal (DDI 507-513):** az aktuális nyomvonal száma, a tőle balra és jobbra lévő nyomvonalak, a nyomvonaltávolság, egy táblák között is egyedi referenciavonal-azonosító, valamint az eltérés a vezetővonaltól, 250 ms-onként, amíg az AgOpenGPS-ben van aktív nyomvonal.

## Közreműködés

Kérlek, a pull requestek legyenek kicsik, és egyetlen változtatásról szóljanak. Az a PR, amelyik egy
hibát javít vagy egy képességet ad hozzá, sokkal gyorsabban átnézhető (és szükség esetén
visszavonható), mint az, amelyik több, egymástól független változtatást fog össze. Ha azon kapod
magad, hogy egynél több dolgot javítasz, inkább bontsd szét a munkát külön PR-ekre.

Commit előtt érdemes lefuttatni ezeket a parancsokat: (telepítve kell lennie az LLVM projektnek)
 ```powershell
git ls-files | Select-String '\.(c|cc|cpp|cxx|h|hh|hpp|hxx|proto)$' | ForEach-Object {
    clang-format -i $_.ToString()
}
```

A cmake-format telepítése: 
```powershell
python -m pip install --upgrade pip
pip install cmake-format pyyaml
```
Utána így futtasd:
```powershell
Get-ChildItem -Recurse -Filter CMakeLists.txt | ForEach-Object {
    python -m cmakelang.format -i $_.FullName
}
```
