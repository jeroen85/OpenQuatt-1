# Experiment: controllerherstart als initialisatie

**Status: alleen hostproef, niet geschikt voor firmware of merge.** Basis: upstream dev `ac44a7b79e243a1e0da8466f944da78e2dc3fc9c`. Onafhankelijke variant naast #1099 en het Codex-experiment. Geen bestaande productieheaders of firmware-entrypoints gewijzigd. De oude overname is in deze branch nog aanwezig; deze proef is geen gerealiseerde reductie van de productiecode.

## Ontwerp

Eén tijdelijke episode per betrokken unit. De boot-owner beoordeelt actuele feiten en neemt één beslissing: observeren/vasthouden, reguliere waarden initialiseren, een reguliere opdracht uitvoeren, of terug naar normale lifecycle (eventueel met stop). Geen aparte CM, taak, PI, dispatch, startquota, of timer vanaf adoptie. De 45/120/300 s zijn voorlopige beleidsgrenzen vanaf één bootmoment; de langere uitzondering geldt uitsluitend voor de controllerdip met tijdelijk ontbrekende geselecteerde OT-data. De 60 s technische vrijgave en normale veiligheidscontroles zijn externe, bestaande voorwaarden.

`policy.h` is een eerste vervangingskandidaat voor de overnamebeslissing, uitsluitend op de host. `Facts` bevat al beoordeelde, actuele bewijzen. Dit is een contract voor de adapter, niet een implementatie van Modbus-freshness, opslag of veiligheid. Een positieve INIT initialiseert uitsluitend een bevestigde draaiende unit, zonder write. APPLY laat alleen het actuele, normale doel uitvoeren via de bestaande guards. NORMAL geeft geen nieuw startrecht. STOP betekent de normale stoplifecycle, waarbij een onafhankelijke veiligheidsstop altijd voorrang houdt op een beschermcyclus. PROTECT laat de bestaande ODU-bescherming eigenaar. De episode zelf schrijft niets.

Een geldige eind-F0 na de gewone requestketen is een stop; een leeg of door opstart gemaskeerd request is geen geldige eind-F0. Een bevestiging moet aan de eigen fysieke unit en het actuele doel zijn gekoppeld. De adapter moet bewijzen dat de read na het doel en eventuele writes/retries is verstuurd. De token in de hostproef modelleert dat bewijs, maar implementeert geen busprotocol. Gebruik geen nieuw transactieprotocol als bestaande serialisatie en readback dit al eenduidig maken.

## Concrete bevinding op dev

De eerste preflowtest in `oq_supervisory_state_logic.h` respecteert een actieve HP, maar `oq_hp_supervisory_logic.h::decide_heating_mode` kiest met CM0 en base_target 2 alsnog CM1. Alleen initialiseren van compressorlevels is dus niet voldoende. `dev_probe.py` compileert de betrokken echte helpers en een tijdelijke variant van de modebeslissing met één generiek feit: reeds bewezen voortgezette verwarming en circulatie. Bij normale koude start blijft de preflow ongewijzigd. Bij onvoldoende flow, geen beschikbare HP of ketelfallback blijft de bestaande beslissing intact. Dit is **geen** bewijs dat de complete supervisory runtime veilig CM1 kan overslaan: de eerdere timer-, override-, safety- en fallbackpaden moeten nog worden meegenomen.

De gewone candidate- en single-owner-logica kan al de bestaande draaiende unit herkennen zonder overnamevoorspelling. De bestaande minimum-uit-guard kan de stilstaande peer blijven blokkeren. De gewone minimumlooptijd kan een ruwe F0 wijzigen; de finale aanvraag telt.

## Beoogde vervanging (geen extra firmwarelaag)

| Bestaande plek | Doel |
|---|---|
| oq_hp_boot_resume.h / oq_boot_resume_runtime.h / Incident Manager | Eén owner, één korte episode. Opbouw actuele feiten en stopveto; verwijder dubbele snapshots en muterende update vanuit writeguard. |
| Thermal Actuator | Hergebruik eenmalige initialisatie van werkelijk toegepast fysiek niveau, modus en bestaande runtimewaarden. Geen uit NVS afgespeelde niveaus of verzonnen starts. |
| Supervisory State | Normale CM kiezen uit aangetroffen toestand. Onderzoek de minimale algemene verbetering van reeds bewezen preflow; geen nieuwe boot-CM. |
| Power House en Heating Curve | Verwijder candidate_during_boot_resume, fixed_level/fixed_boot_level en boot-hold uitzonderingen als volledige normale keten bewezen is. Initialiseer Duo-status bij de eerste bruikbare dispatch, niet vóór een CM0-reset. |
| Thermal Request | Gebruik gewone voltooide aanvraag en generieke publicatievolgorde; geen aparte request-regelaar. |
| Flow | Behoud pompstand tijdens veilige acquisitie; seed AUTO eenmaal uit verse R2010/R2015, gemeten flow en normale last-good. Verschillende Duo-PWM niet blind gelijkmaken. Onafhankelijke naloop en echte low-flow ingrepen blijven. |
| NVS / OTA | Bestaande eenmalige recordvalidatie en min-off-credit behouden. Duurzaam onopgelost masker moet alle resetroutes blokkeren vóór een nieuw herstelrecht. Alleen wissen na eigen bevestigde overname of bevestigde stilstand. |

De 180 s extra bescherming wordt niet klakkeloos geschrapt: bewijs equivalent gedrag voor defrost/olieretour (inclusief net geëindigde beschermcyclus), gewone minimum-runtime en frequentietoestemming. Geen blanket verbod op iPWM 50 voor echte veiligheidsaanvragen.

## Herhaalbare controles

Vanaf repo-root:

```sh
clang++ -std=c++17 -Wall -Wextra -Werror -fsanitize=undefined -fno-sanitize-recover=all tests/experiments/boot_resume_initialization/policy_test.cpp -o /tmp/oq-resume-policy
/tmp/oq-resume-policy
CXX=clang++ python3 tests/experiments/boot_resume_initialization/dev_probe.py
```

Tijdens uitwerking is de pure policy-test lokaal met bovenstaande compilerflags geslaagd. De bronproef is lokaal geslaagd met vanuit de gepinde GitHub-bron overgenomen helperblokken en de volledige restart-guard (blob be5dcd4988b9eeeb10b347b106226de62a39220c, lokaal identieke Git blobhash). De lokale omgeving kan geen volledige GitHub-checkout ophalen; daarom is het draaien vanuit een echte checkout nog een open verificatiepunt. Geen ESPHome-build, repositorybrede CI, onafhankelijk reviewteam, HIL of fysieke reset uitgevoerd.

## Volgende implementatiestap

Eerst één geïntegreerde hostproef met de daadwerkelijke supervisory-tick, strategie, dispatch, Thermal Request en actuator. Injecteer actuele fysieke receipts en laat het normale systeem zelf de mode, topologie en aanvraag kiezen. Controleer asymmetrische Duo, beide actief, peer offline, echte finale F0, frequentieveto, veranderende inputs en stale positieve retries. Verbind vervolgens de bestaande Modbus-bevestiging, NVS en pomp. Verwijder de oude architectuur in dezelfde gevalideerde vervanging, niet als tweede parallelle productie-implementatie.

Vóór firmwaregebruik: echte bronbuilds, behoud regressies, virtuele HIL, fysieke POWERON/BROWNOUT en tweede reset op dezelfde firmware, onafhankelijke cold review. Meet de totale resterende overnamecode en afhankelijkheden ten opzichte van upstream dev, niet alleen de diff.

## Tweede iteratie: initialiseren vóór vraagberekening

De episode initialiseert nu bij voldoende actueel fysiek bewijs en bestaande technische vrijgave, ook als warmtevraag nog niet berekend of OT tijdelijk afwezig is. Dit is geen vrijgave voor een positieve write. Tijdens wachten worden oude aanvragen verworpen. De eerste reguliere aanvraag moet na de seed en uit de actuele bron/dispatch komen; een oud generatie-ID of twee verschillende doelen onder hetzelfde ID mag niet tot vrijgave leiden. De OT-uitzondering wordt alleen bij het eerste tijdige veiligheidsbewijs toegekend; geen verlenging door later verlies van OT. Deze conservatieve keuze vergt nog toetsing aan de echte OT-broninitialisatie.

De herziene pure policy en bijbehorende test zijn lokaal met clang++ en UBSan uitgevoerd; de Git-blobhashes komen overeen met de lokaal geteste bestanden. Dat is geen firmwarevalidatie.

## Verticale verwijderproef: Power House

`chain_probe.py` bouwt eerst de ongewijzigde Power House-chain uit de checkout. Vervolgens extraheert hij via de bestaande testinfrastructuur de echte Thermal Request-, actuator- en Incident Manager-methoden. In tijdelijke kopieën wordt de oude kandidaatvoorspelling/fixed-level in de bestaande testfixture vervangen door gewone kandidaatselectie; de boot-hold uit de geëxtraheerde actuator wordt verwijderd. De productieboom verandert niet. De oorspronkelijke seed van toegepaste regelvariabelen wordt hergebruikt vóór dispatch. `chain_probe.cpp` verbindt deze onderdelen met de nieuwe episode en de bestaande gesimuleerde Modbus-bus.

```sh
CXX=clang++ OPENQUATT_TEST_SANITIZERS=address,undefined python3 tests/experiments/boot_resume_initialization/chain_probe.py
```

De proef specificeert HP1, HP2 en beide draaiend, afzonderlijke bevestiging, reguliere F0 voor beide spiegelgevallen en een hard low-flow-veto tussen enqueue en dispatch. De echte commando-guard blijft actief. De fixture kiest de CM2, levert de technische vrijgave, een vaste performancetabel, broninputs en de readback-token. Een nul-watt dispatcherinput is geen bewijs van een nulvraag van de echte thermostaat. De proef test geen daadwerkelijke Supervisory State-tick, volledige Power House-runtime, Heating Curve, echte Modbus-transactieprovenance, NVS of hydrauliek.

De script-syntax en bronankers zijn lokaal gecontroleerd. De volledige C++-keten is vervolgens vanuit een echte checkout op de fork gebouwd en uitgevoerd. De aparte, branchgebonden workflow gebruikt alleen leesrechten en publiceert geen firmware.

| Test op commit `53788b1` | Resultaat |
|---|---|
| Pure policy, UBSan | PASS |
| Ongewijzigde Power House-chain, ASan/UBSan | PASS |
| Trial: HP1, HP2 en beide draaiend; eigen bevestiging en geen nieuwe starts | PASS |
| Trial: normale eind-F0 voor beide spiegelgevallen; W3999=0 en W1999=0 | PASS |
| Trial: F17 → F8 via gewone dispatch, request en actuator; R1999 bevestigd pas na werkelijke gesimuleerde write | PASS |
| Trial: 0 W met actieve gewone minimumlooptijd → F1 | PASS |
| Trial: hard low-flow-veto tussen enqueue en dispatch; positieve write geweigerd | PASS |

[GitHub Actions-bewijs op `53788b1`](https://github.com/jeroen85/OpenQuatt-1/actions/runs/49382934193). De vorige ketenproef zonder de laatste modulatie- en min-runtimegevallen was eveneens groen ([run](https://github.com/jeroen85/OpenQuatt-1/actions/runs/49382591401)).

Dit bewijst dat in de afgebakende Power House-fixture gewone dispatch, request en actuator kunnen overnemen na een eenmalige seed, zonder vaste bootniveaus of de extra 180 s-hold in de trial. Het bewijst niet dat alle voorgeschiedenis van defrost/olieretour, de werkelijke CM- en broninitialisatie, fysieke pomp, resetpaden of volledige firmware equivalent zijn. De productieboom is nog ongewijzigd. Het alternatief mag nog niet worden gebruikt als firmware.
