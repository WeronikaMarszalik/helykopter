# Sterowanie S107 z klawiatury

Stan: 2026-12-30. Firmware `parakopter-tx-2`, protokół USB-UART 1.
Zakres gazu: **0–127**. Panel steruje przez urządzenie
`/dev/helykopter`, które tworzy sterownik jądra z katalogu `kernel-driver/`.

Polecenia uruchamiaj w katalogu `kernel-driver/controller/`.

## Uruchomienie

Jednorazowo skompiluj i zainstaluj sterownik w katalogu `kernel-driver/`
oraz dodaj się do grupy z dostępem do urządzenia, a potem zaloguj się ponownie.

```bash
make
sudo make install
sudo usermod -aG dialout $USER
```

Sterownik ładuje się sam po podłączeniu ESP32. Po aktualizacji jądra trzeba
ponownie wykonać `make` i `sudo make install`.

1. Podłącz ESP32 (płytkę ESP32-D0WD-V3 z CP2102) przez USB.
2. Uruchom `python3 tools/control_panel.py` i otwórz **http://127.0.0.1:8765/**.
3. Panel łączy się z płytką przy uruchomieniu. Jeżeli podłączono ją później,
   kliknij **Połącz**. Status „Gotowy · gaz 0” pochodzi z ESP32.
4. Wyłącz fabryczny pilot, skieruj diody na helikopter. Zaznacz
   **Włącz sterowanie** i przytrzymaj **Spację**.
5. Trzymając Spację, zwiększaj gaz klawiszem **W** i steruj strzałkami.

| Klawisz | Działanie |
|---|---|
| Spacja, trzymana | Rozpoczyna i utrzymuje nadawanie |
| W / S | Zwiększa / zmniejsza gaz o 2 co 100 ms, zakres 0–127 |
| ← / → | Skręt w lewo / prawo |
| ↑ / ↓ | Przód / tył |
| Esc lub puszczenie Spacji | STOP, gaz 0, wycentrowanie kierunków |

Puszczenie W/S zachowuje ustawiony gaz podczas trzymania Spacji.
Puszczenie strzałki centruje odpowiednią oś (63). Przeciwne klawisze się
znoszą. Każda nowa sesja rozpoczyna się od gazu 0 i osi 63, także jeśli
wcześniej ustawiono suwaki inaczej. Przytrzymanie W od zera do maksimum
trwa około 6,4 s. Procent przy suwaku opisuje polecenie gazu, nie pomiar obrotów.

Można również przytrzymać przycisk myszą; W/S i strzałki działają wtedy tak
samo. Suwaki pozwalają ustawić wartości bezpośrednio podczas nadawania,
np. trzymając Spację. Samo przesunięcie suwaka w stanie bezczynności niczego
nie nadaje. Zaznaczenie pola „Włącz sterowanie” ustawia fokus na przycisku,
więc od razu można użyć Spacji. W polach wyboru i edycji zwykłe klawisze
nie rozpoczynają sterowania; Esc zawsze uruchamia STOP.

## Kierunki, kanał i trymer

- Domyślne wychylenie strzałek: 32, czyli około połowy zakresu. Suwak
  **Wychylenie strzałek** pozwala wybrać 1–64, do pełnego zakresu 0–127.
- Z logów przyjęto lewo = większy bajt A, prawo = mniejszy A,
  przód = mniejszy B, tył = większy B. Reakcja fizyczna wymaga potwierdzenia.
  W ustawieniach można osobno odwrócić lewo/prawo i przód/tył.
- Kanał i odwrócenie osi zmienia się po STOP. Domyślnie bit 1, zgodny
  z ramką wzorcową. Fizyczne przypisanie bitów do A/B nie jest potwierdzone.
- Początkowa wartość trymera, 81, pochodzi z ramki wzorcowej. Panel nie miesza
  trymera ze skrętem i nie kompensuje skrętu zależnie od gazu.

## STOP i utrata połączenia

- Samo USB, reset lub otwarcie panelu nie powoduje emisji. GPIO4 startuje LOW.
- Nadawanie wymaga aktywnego przytrzymania Spacji albo przycisku. Puszczenie,
  Esc, STOP, wyłączenie sterowania, utrata fokusu okna lub ukrycie karty
  zeruje gaz i kończy sesję. Powrót do okna nie wznawia nadawania.
- SET jest wysyłany co około 120 ms. Serwer nie odtwarza starych poleceń.
  Serwer wysyła STOP po około 380 ms bez polecenia z przeglądarki, sterownik
  wymaga nowej sesji po 400 ms bez SET, a ESP32 zatrzymuje się samo po 500 ms.
- Sterownik wysyła STOP także wtedy, gdy panel zakończy działanie z powodu awarii.
- Każda sesja musi zacząć się od gazu 0, czego pilnuje sterownik. Po zatrzymaniu
  nową sesję można rozpocząć po 1 s.
- STOP unieważnia sesję; spóźniony lub powtórzony SET nie przywraca jej.
  Po aktywnym sterowaniu ESP32 wysyła 3 ramki z gazem 0 na ostatnim kanale,
  następnie wyłącza nadajnik.
- Przełączenie kanału w trakcie sesji jest odrzucane także przez
  sterownik i firmware.
- STOP jest poleceniem IR: helikopter musi odbierać nadajnik. Odłączenie
  zasilania USB uniemożliwia wysłanie STOP. Przed lotem trzeba sprawdzić
  kierunki i reakcję modelu na STOP oraz zanik IR bez łopat. Testy programu
  nie potwierdzają zachowania fizycznego helikoptera.
- Puszczenie Spacji nie oznacza łagodnego lądowania. Do zmniejszania gazu
  służy S; puszczenie Spacji uruchamia gaz 0.

## Diagnostyka IR

Odbiornik VS1838B jest opcjonalny. Przy jego braku pole odbiornika pozostaje
niezaznaczone, RX nie jest kryterium blokującym sterowanie.

**Uruchom test IR · 2 s** odtwarza 11 ramek z gazem 0 przy wyłączonym
helikopterze i fabrycznym pilocie. Wzorzec `3F 3F 80 51` pochodzi z
kompletnej ramki #263, linia 46 w
`windows-prework/logs/device-monitor-261029-114318.log`.
TX potwierdza wykonanie przebiegu przez ESP32, a nie odbiór przez helikopter.
Z podłączonym odbiornikiem celem jest 10 kolejnych kompletnych ramek wzorcowych;
odczyt z błędem lub przepełnieniem przerywa serię.

Aktualny nadajnik: GPIO4 → 1 kΩ → baza BC547B; emiter → GND;
47 kΩ baza–GND; osobny rezystor każdej diody z 3V3, katody do kolektora.
Rezystory: 180 Ω dla IR1 i IR2 ze starego pilota, 220 Ω dla IR3.
Pomiar około 2,2 V na rezystorach 220 Ω wykonano wcześniej ze zwartym
kolektorem do GND: około 10 mA na gałąź. To nie pomiar prądu przy nadawaniu.
Mostek diagnostyczny c20–c22 musi być usunięty przed sterowaniem.

## Architektura i protokół

`ui/ → HTTP 127.0.0.1 → tools/control_panel.py → /dev/helykopter → USB-UART 115200 → ESP32 → GPIO4 → IR`.
Opcjonalny odbiornik: VS1838B → GPIO14. LED na płytce: GPIO2.

Nośna sprzętowa LEDC: 38 kHz, około 33% wypełnienia.
Okres ramki: 183 ms start–start. Parametry pochodzą z założeń i logów
zdemodulowanych; dokładna nośna pilota nie została zmierzona.
Nowe ramki: nagłówek 2096/1968 µs, mark 354 µs, space 248/662 µs,
32 bity MSB first, stop mark 354 µs. TEST używa oryginalnych czasów wzorca.

Panel zapisuje do `/dev/helykopter` jedno polecenie na raz i odczytuje z niego
odpowiedzi ESP32 w formacie JSON Lines.

```text
SET <gaz:0..127> <skręt:0..127> <pochylenie:0..127> [<trymer:0..127> <kanał:0..1>]
STOP
TEST
```

Bez trymera i kanału sterownik przyjmuje wartości 81 i 1. Nieprzyjęte polecenie
kończy się błędem zapisu.

| Błąd | Znaczenie |
|---|---|
| `EPERM` | Sesja nie zaczyna się od gazu 0 lub kanał zmieniono w trakcie sesji |
| `EBUSY` | Poprzednia sesja lub test IR jeszcze się kończy |
| `ENODEV` | ESP32 nie jest podłączone |
| `EINVAL`, `ERANGE` | Nieznane polecenie lub wartość spoza zakresu |

Sesję z ESP32 prowadzi sterownik, który dodaje polecenie ARM, numer sesji
i rosnący numer polecenia. Do ESP32 trafiają poniższe polecenia ASCII zakończone LF.

```text
STATUS
TEST
ARM <sesja:1..2147483647>
SET <sesja> <numer_rosnący> <gaz:0..127> <skręt:0..127> <pochylenie:0..127> <trymer:0..127> <kanał:0..1>
STOP
```

Backend wymaga firmware `parakopter-tx-2`, protokołu 1, gotowego PWM
i świeżej telemetrii. Dla `/api/arm` wymaga `controls_enabled: true` i identyfikatora
właściciela sesji. Host/Origin ograniczono do 127.0.0.1; żądania POST wymagają
losowego tokenu. Nie publikować serwera w sieci.

## Testy i kompilacja

- `test/controller_native.cpp`: kodowanie ramek, zakresy, watchdog, STOP,
  blokada kanału, duplikaty i przepełnienie zegara.
- `test/test_control_panel.py`: serwer z atrapą sterownika.
- `test/keyboard.cjs`: klawiatura i `ui/app.js` z atrapą DOM i serwera.

Testy nie łączą się z urządzeniem.
Firmware kompiluje się z pakietem Arduino ESP32 3.3.11.

```bash
mkdir -p .local
python3 -m unittest discover -s test -p test_control_panel.py -v
node test/keyboard.cjs
g++ -std=c++17 -Wall -Wextra -Werror test/controller_native.cpp -o .local/controller_native
./.local/controller_native
bash tools/build-firmware.sh
```

Wgrywanie wymaga portu szeregowego, który udostępnia sterownik `cp210x`.
Zamknij panel, w katalogu `kernel-driver/` przełącz płytkę na `cp210x`
poleceniem `sudo make serial`, a potem uruchom
`bash tools/build-firmware.sh --upload --port /dev/ttyUSB0`.
Po wgraniu wróć do własnego sterownika poleceniem `sudo make driver`.
Skrypt wymaga `arduino-cli` z pakietem `esp32:esp32`.
