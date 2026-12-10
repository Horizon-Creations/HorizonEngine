# UI-Designer: alle Tastenkürzel und Mausgesten

Stand 10.12.2026 (`release/0.8.0`). Gilt im Widget-Designer (`UIEditorPanel.cpp`), Ansicht
„Designer“. Ctrl steht auf dem Mac für Cmd, Alt für Option. Die Kürzel wirken nur, wenn kein
Textfeld die Tastatur hat; im Try-Modus gehören alle Tasten dem laufenden Widget (nur Ctrl+S
speichert dann noch). Die globale Seite *Preferences ▸ Shortcuts* listet diese Kürzel bewusst
nicht, sie gehören dem Designer selbst. Im Editor zeigt der Tooltip (F1) jeder Aktion ihr Kürzel.

## Datei und Verlauf

| Kürzel | Wirkung |
|---|---|
| Ctrl+S | Widget speichern |
| Ctrl+Z | Rückgängig |
| Ctrl+Shift+Z, Ctrl+Y | Wiederholen |

## Auswahl

| Kürzel / Geste | Wirkung |
|---|---|
| Klick (Canvas oder Hierarchie) | Element auswählen |
| Shift+Klick | Element zur Auswahl hinzufügen / entfernen |
| Ziehen auf leerer Fläche | Auswahlrahmen (nimmt, was ganz drin liegt) |
| Shift+Ziehen auf leerer Fläche | Auswahlrahmen, ergänzt die Auswahl |
| Ctrl+A | Alle Elemente der obersten Ebene auswählen |

## Bearbeiten (immer die ganze Auswahl, ein Undo-Schritt)

| Kürzel | Wirkung |
|---|---|
| Entf (Delete) | Löschen (Backspace löscht bewusst nicht) |
| Ctrl+D | Duplizieren |
| Ctrl+C / Ctrl+X / Ctrl+V | Kopieren / Ausschneiden / Einfügen |
| Pfeiltasten (Canvas hat den Fokus) | Um 1 Einheit verschieben |
| Shift+Pfeiltasten | Um 10 Einheiten verschieben |

## Hierarchie: ganze Teilbäume verschieben

Jede dieser Aktionen nimmt das Element mit allen Kindern mit, behält Anker und Platz auf dem
Canvas (in einer Layout-Box platziert die Box) und ist ein Undo-Schritt. Auch im Kontextmenü
unter „Move“.

| Kürzel / Geste | Wirkung |
|---|---|
| Alt+↑ | Ein Platz nach vorn unter den Geschwistern (in Panels: weiter nach hinten gezeichnet) |
| Alt+↓ | Ein Platz nach hinten unter den Geschwistern |
| Alt+← | Aus dem Parent heraus, direkt hinter ihn (eine Ebene höher) |
| Alt+→ | Als letztes Kind in das Geschwister darüber |
| Ctrl+Shift+M | „Move To…“: Liste aller möglichen Ziele mit Suche; tippen, Enter nimmt den ersten Treffer, Esc bricht ab |
| Ziehen einer Zeile in der Hierarchie | Oberer/unterer Rand = davor/dahinter, Mitte = hinein (Container breite Mitte, andere Elemente schmale Mitte) |
| Ziehen auf die Zeile „Canvas“ | Auf die oberste Ebene, ans Ende |

## Canvas

| Kürzel / Geste | Wirkung |
|---|---|
| Ziehen eines Elements | Verschieben (mit Einrasten an Kanten und Mitten) |
| Alt während des Ziehens | Einrasten aus (auch beim Pivot) |
| Ctrl während des Ziehens, loslassen | In das Element unter dem Zeiger einhängen (jeder Typ außer ListView); grüner Rahmen „Into …“ zeigt das Ziel |
| Ziehen eines Kinds einer Layout-Box | Aus der Box heraus in den Container unter dem Zeiger, oder innerhalb der Box an die markierte Stelle |
| Ziehen an den Griffen | Größe ändern |
| Ziehen am Pivot-Punkt | Pivot verschieben, das Element bleibt stehen |
| Doppelklick auf eingebettetes Widget | Dieses Widget in eigenem Tab öffnen |
| Rechtsklick | Element-Menü (Copy, Cut, Paste, Duplicate, Wrap In, Change Type, Move, Hidden/Locked, Delete) |
| Mausrad / Ctrl+Mausrad | Zoomen (Trackpad: Wischen schiebt, Ctrl+Wischen oder Pinch zoomt) |
| Mittlere oder rechte Maustaste ziehen | Ansicht verschieben |

## Try-Modus (Widget läuft im Canvas)

| Taste | Wirkung |
|---|---|
| Tab / Shift+Tab | Fokus weiter / zurück |
| Pfeiltasten, Gamepad-Steuerkreuz/Stick | Fokus bewegen |
| Enter / Leertaste, Gamepad A | Fokussiertes Element auslösen |
| Esc, Gamepad B | Oberste Ebene (Popup, Menü) schließen |
| In Textfeldern | Übliche Textbearbeitung inkl. Ctrl+A/C/X/V/Z/Y, Alt/Ctrl+←/→ wortweise |
