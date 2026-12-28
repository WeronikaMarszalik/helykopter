# helykopter
Opracowanie interfejsu do sterowania helikopterem Syma S107(zabawka): analiza protokołu pilota, nadajnik IR, firmware mikrokontrolera, własny sterownik w jądrze Linux i aplikacja użytkownika. Helikopter bez modyfikacji.

## Struktura repozytorium

- `windows-prework/` – etap 1, zakończony: firmware ESP32, panel sterowania, dekoder, logi i dokumentacja. Polecenia i ścieżki z dokumentacji odnoszą się do tego katalogu.
- `kernel-driver/` – etap 2: sterownik w jądrze Linux.
  - `controller/` – firmware ESP32 i panel sterowania przeniesione z etapu 1 na Linuksa.
