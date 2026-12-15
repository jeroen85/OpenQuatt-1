# Herstart van een draaiende verwarmingscyclus — ontwerp en review

## Doel

Een controllerherstart is een alternatieve initialisatie van de bestaande
regeling. De buitenunits kunnen blijven draaien terwijl de controller
herstart. De firmware neemt uitsluitend een aantoonbaar bestaande, toegestane
verwarmingscyclus over; zij start geen compressor op basis van oude commando's.

Deze implementatie vervangt de bestaande verspreide overnamelogica op dev.
Er is geen tweede strategie, experimenteel firmwarepackage of nieuwe Control
Mode. De reguliere Power House- en stooklijnstrategieën krijgen de werkelijke
toestand als uitgangspunt.

## Regelketen

1. **Toelating.** De bestaande restart-handoff valideert image, configuratie
   en resetcontext. De gemeenschappelijke NVS-marker wordt vóór het consumeren
   van het oude record vastgelegd. Een onopgeloste marker geeft nooit positief
   startrecht. POWERON/BROWNOUT zijn alleen op de Q toegelaten; crash/watchdog
   hebben geen live-overnamepad. De bestaande minimum-uit-tijd blijft apart.
2. **Observatie.** Per HP worden de aangevraagde modus (R3999), het
   fysieke aangevraagde niveau (R1999), de werkmodus (R2099) en de
   compressorfrequentie (R2103) vers beoordeeld. De incident-manager,
   identiteit/frequentietabel, actuele flow, watertemperatuur en toestemming
   blijven onafhankelijke voorwaarden. Standby, een nulcommando of ongeldige
   terugmelding mogen geen nieuwe start veroorzaken.
3. **Initialisatie.** Zodra live veiligheidsbewijs en technische
   verbindingsvrijgave beschikbaar zijn, initialiseert de bestaande actuator
   eenmaal zijn toegepaste niveau en runtimegegevens. Er wordt geen startquota
   verbruikt. Zonder betrouwbare pre-reboot-looptijd begint de bestaande
   minimumlooptijd conservatief opnieuw. Een stilstaande peer krijgt geen
   positief startrecht zolang een overname loopt.
4. **Normale regeling.** Supervisory State kan aantoonbaar aanwezige
   verwarming en circulatie gebruiken in plaats van een nieuwe preflow.
   De gewone Single/Duo-toestand wordt geïnitialiseerd bij de overgang naar
   verwarmen. Een oudere strategie-uitvoer vervalt bij de seed. Dit geldt ook
   voor een nulvraag berekend vóór herstel van het Power House-geheugen.
   Power House en Heating Curve hebben geen vaste bootniveaus meer.
5. **Overdracht.** De gewone strategie publiceert een geldige dispatch. De
   reguliere requestketen publiceert haar voltooide aanvraag. Elke nieuwe
   dispatch maakt de vorige requestpublicatie ongeldig, ook bij identieke
   niveaus. De actuator is eigenaar van het uiteindelijke fysiek gemapte
   doel; alleen actuele normale doelen mogen naar de ODU. Per unit moet
   een latere fysieke readback van modus en niveau het doel bevestigen.
   Een nieuwe write naar een relevant register trekt die bevestiging in.
6. **Afsluiten.** Na bevestiging is de overname klaar. Een geldige nulvraag,
   stopveto of verlopen termijn gebruikt de bestaande stoplifecycle en
   minimum-uit-beveiliging. De NVS-marker wordt pas gewist als alle nog
   betrokken units bevestigd zijn overgedragen of stilstaan. Een nieuwe
   onderbreking mag geen nieuw overnamevenster openen.

## Grenzen en eigenaarschap

| Functie | Eigenaar |
| --- | --- |
| Resetcontext, eenmalige NVS-toelating, minimum-uit-credit | bestaande Restart Handoff |
| Begrensde observatie/initialisatie en technische vrijgave | Incident Manager + bestaande boot-resume policy |
| Modus en Single/Duo-topologie | bestaande Supervisory State |
| Warmtevraag en dispatch | Power House of Heating Curve |
| Afgeronde reguliere aanvraag | Thermal Request |
| Seed en uiteindelijke fysieke opdracht | Thermal Actuator |
| Pomp, PI en normale naloop | bestaande Flow Runtime |
| Enqueue/dispatch-veto en fysieke readback | bestaande Modbus- en incidentbewaking |

De Modbus-writeguard voert geen tweede overnametoestandsmachine uit. Hij
controleert actuele voorwaarden en meldt de werkelijk aangeboden frame-range
voor readbackbewijs. De pompregeling kan na bewezen circulatie in een normale
verwarmings-CM hervatten zonder te wachten op de laatste compressorbevestiging.
Onafhankelijke veiligheidsaanvragen voor maximale circulatie blijven mogelijk.

## Tijdgrenzen

De bestaande veiligheidsacquisitie is maximaal 45 s, de normale
overnametermijn 120 s. Alleen een bij het eerste veiligheidsbewijs aantoonbaar
ontbrekende geselecteerde OT-input bij een live dip kan het venster tot
maximaal 300 s verlengen. Een latere OT-uitval start geen nieuwe timer.
De bestaande technische linkvrijgave (minimaal 60 s) wordt niet opgeheven.
De termijn geldt vanaf het boot-/acquisitiemoment, niet vanaf de eerste seed.

Defrost en olieretour blijven ODU-eigendom tijdens een aantoonbare veilige
beschermcyclus. De gewone opdracht wordt tijdens die cyclus ingetrokken.
Een harde stop heeft altijd prioriteit. De huidige keuze bij het absolute
einde van het venster is conservatief stoppen; kwalificeer en beoordeel
expliciet of een normale stop bij een langere beschermcyclus aan de ODU
moet worden overgedragen zonder nieuwe positieve hersteltermijn.

## Verwijderde architectuur

- kandidaatvoorspelling vóór initialisatie in beide strategieën;
- fixed-level restricties in de optimizer;
- extra 180 s boot-compressorhold;
- extra koppeling van de pomp aan de oude compressorhold;
- muterende overname-update vanuit de Modbus-writeguard;
- aparte positieve toelating voor herhaalde live resets.

De bestaande, functioneel zelfstandige OTA-guard, normale minimumlooptijd,
minimum-uit-tijd, NVS-credit, begrensd Power House-geheugen en
ODU-beschermcycli blijven bestaan. Dit is geen algemene refactor daarvan.

Op revisie 29c11cc is de totale productiediff tegen de oorspronkelijke
upstream-dev ac44a7b: 19 bestanden, +579/-253 regels (netto +326).
Daarbinnen verdwijnen kandidaat- en fixed-level uitzonderingen uit de
normale strategieën. Dit is een reductie ten opzichte van de eerder
beoordeelde uitbreiding van #1099, geen bewijs dat de totale codevoetafdruk
kleiner is dan de uitgangsversie. Beoordeel de resterende complexiteit
inhoudelijk, niet alleen op regelaantallen.

## Aantoonbare validatie

De volledige CI-run [49476498890](https://github.com/jeroen85/OpenQuatt-1/actions/runs/49476498890)
op revisie `80d7fb9f03a578772b534c990244ed71772d812d` is groen:

- 167 reguliere hostprogramma's, met ASan/UBSan;
- 676 Python-tests; HIL-harness- en docscontracten; C++-formatteringscontrole;
- geldige Single, Duo en Duo-HIL configuraties;
- daadwerkelijke Single- en Duo-firmwarecompilaties;
- virtuele softwareherstart van de echte Duo-firmware, beide HP's draaien;
  498/498 Modbus-antwoorden, geen panic, beide normale doelen bevestigd,
  geen ongewenst compressorstop-/pompstop-/iPWM50-commando.
  Eerste volledige reguliere toestand waargenomen op 114,089 s
  (observatietijd, niet noodzakelijk het precieze bevestigingsmoment).

Ook de twee eerdere gepinde virtuele Duo-herstarts waren groen. De
kleine marge tot de 120 s-deadline vraagt aandacht; verruim die termijn
niet zonder inzicht in de echte timing.

De uitbreiding van de virtuele runner gebruikt exact emulatorrevisie
`b0a0102bab76d4e135fbfc850f72a7a4588a0102`, de gewone Duo-factory-bin en
ongewijzigde productietimers. De firmwarehash en bronrevisie worden in CI
vastgelegd. De virtuele tests gebruiken een geïsoleerde eigen flashkopie
en loopbacknetwerk, geen fysieke controller.

Nieuwe matrix: Duo/HP1/HP2 met softwareherstart, Duo met harde
emulatorreset en Duo met native OTA tijdens actieve verwarming. Bij
asymmetrische Duo wordt de normale Auto-stand vóór herstart hersteld,
zodat de stilstaande peer niet kunstmatig geblokkeerd is. Harde reset
kwalificeert live-admissie alleen als de firmware die werkelijk logt.
OTA vereist ook bevestiging van de geschreven appbytes/partitie.
Een volledige PASS vereist de volledige Modbus-schrijfhistorie,
onafhankelijke ODU-frequenties en afzonderlijke normale handoffbevestiging.
De uitgebreide matrix is pas bewijs nadat de betreffende run groen is.

## Review- en kwalificatiepunten

- [ ] Laat de definitieve gepinde revisie alle reguliere regressies,
  formatting, builds en de uitgebreide virtuele matrix doorlopen.
- [ ] Beoordeel nulvraag vóór/na seed, met en zonder bewaard comfortgeheugen;
  geldige F0 versus nog ontbrekende aanvraag; actuele frequentie- en
  temperatuurveto's; stale Modbus-frames en onafhankelijke Duo-bevestiging.
- [ ] Controleer bescherming tijdens defrost/olieretour, inclusief
  een cyclus voorbij het herstelvenster en echte veiligheidsstops.
- [ ] Controleer werkelijke hydraulische overname bij afwijkende PWM's,
  ontbrekende pomp-readback, onvoldoende flow en normale naloop.
- [ ] Fysieke Q Single/Duo (testcontroller + simulator): softwareherstart,
  korte native en HTTP-OTA, POWERON/BROWNOUT terwijl de ODUs doorlopen,
  tweede onderbreking en gemengde resetvolgorde; koude standby.
  Leg resetreden, firmwarehash, de doorlopende ODU-klok, volledige
  schrijf/readback-evidentie, pomp/flow en bevestigde stop/minimum-uit-tijd
  vast. Een virtuele reset is geen fysieke power-on- of brownoutproef.
- [ ] Fysieke geheugenevidence en worst-case allocatiemarge volgens
  CONTRIBUTING/AGENTS, waar van toepassing.
- [ ] Onafhankelijke cold review van de uiteindelijke productie-diff,
  inclusief journal/marker-foutpaden, ODU-commandobevestiging en timing.

Geen hardware is in deze ontwikkeling geflasht. Zonder fysieke
resetkwalificatie en onafhankelijke review is dit geen merge-/releasevrijgave.
