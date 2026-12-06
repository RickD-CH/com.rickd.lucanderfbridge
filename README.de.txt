Steuert eine Lucande / LUQOM Deckenleuchte mit der 2,4-GHz-Fernbedienung LC001-08 über Homey Pro. Nur lokal: keine Cloud, kein Konto.

BRAUCHT EINE SELBSTGEBAUTE BRÜCKE. Du brauchst einen ESP32 (WLAN) und einen Arduino Nano 33 BLE (Funk), die du selbst baust und flashst. Ohne sie tut die App nichts. Verdrahtung und Firmware sind im Community-Thema und auf GitHub verlinkt. Die Brücke muss in Funkreichweite der Leuchte stehen, die App findet sie automatisch im Netzwerk.

Entwickelt und getestet mit einer Leuchte und einer Fernbedienung vom Typ LC001-08. Andere Lucande- / LUQOM-Leuchten oder -Fernbedienungen werden nicht unterstützt. Nicht mit Lucande oder LUQOM verbunden.

Die Leuchte wird als normales Homey-Licht hinzugefügt: Ein/Aus, Dimmen und Farbtemperatur. Die Farbtemperatur nutzt die drei Voreinstellungen der Fernbedienung (Warmweiss, Neutralweiss, Kaltweiss). Die App folgt auch der Original-Fernbedienung, Änderungen dort erscheinen in Homey.

Gut zu wissen: Die Leuchte meldet nichts zurück, darum merkt sich die App den Zustand. Wird die Leuchte auch am Netz geschaltet oder gehen Funkpakete verloren, kann der gemerkte Zustand abweichen. Dann helfen die Knöpfe «Zustand umdrehen» oder «Neu synchronisieren», oder 0 % / 100 % Helligkeit, was immer neu synchronisiert.

Flow-Karten: Taste der Fernbedienung gedrückt (Trigger), Leuchte ist an (Bedingung) sowie Aktionen für Nachtlicht, Weisston-Voreinstellung, in 60 Sekunden ausschalten, heller/dunkler/wärmer/kälter um Prozent, Szene setzen, langsam überblenden, Einschlaf-Timer (nach Minuten ausschalten oder langsam dunkler dann aus), Helligkeit umschalten ganz runter/ganz hoch (praktisch für einen Doppelklick am Wandtaster), neu synchronisieren und gemerkten Zustand setzen.

Der Energieverbrauch wird aus einer einstellbaren Leistung geschätzt. Basiert auf der Funkprotokoll-Arbeit der Home-Assistant-Community und des Velua-Projekts.
