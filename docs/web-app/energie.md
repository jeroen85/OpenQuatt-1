# Energie en resultaten

Gebruik **Energie** om actuele prestaties te bekijken en **Resultaten** om perioden te vergelijken. Beide staan onder **Verbruik**.

| Waarde | Betekenis |
| --- | --- |
| Elektrisch vermogen (W) | Hoeveel elektriciteit de warmtepomp op dit moment gebruikt |
| Thermisch vermogen (W) | Hoeveel warmte de warmtepomp op dit moment levert |
| Energie (kWh) | Verbruik of geleverde warmte over een periode |
| COP | Verhouding tussen geleverde warmte en elektrisch verbruik bij verwarmen |
| EER | Vergelijkbare verhouding bij koelen |

De actuele COP toont `—` in CM1 (voorloop/naloop), tijdens opstart en ontdooien, of als bedrijfstelemetrie ontbreekt of verouderd is. Buiten CM1 verschijnt COP zodra de compressor bij verwarmen draait en de gemeten warmteafgifte positief is. Negatief thermisch vermogen blijft zichtbaar en telt mee in de netto energiebalans.

Vergelijk dezelfde periode en let op verschillen in buitentemperatuur en gebruik. Eén kort moment vertelt weinig over de prestaties van een hele dag.

## Resultaten

`Resultaten`, onder `Verbruik`, bundelt opgeslagen resultaten en historie. Gebruik dit scherm om prestaties over een langere periode te vergelijken. Voor een snelle diagnose van het actuele regelgedrag is `Diagnose` geschikter.

COP is geleverde warmte gedeeld door **elektrisch verwarmen**; EER is geleverde koeling gedeeld door **elektrisch koelen**. Beide verbruikstellers bevatten ook pomp, voorloop/naloop en standby. Standby volgt de laatst gebruikte verwarmings- of koelmodus, ook na een herstart. Een nieuwe installatie begint bij verwarmen totdat de eerste koelsessie start.

Handmatig verwarmen of koelen in CM100 bepaalt hetzelfde energiedoel; service zonder gekozen thermische modus behoudt het vorige doel.

De bestaande ESPHome-tellers voor totaal, verwarmen en koelen blijven behouden. De nieuwe toerekening geldt vanaf de update; opgeslagen tellerstanden worden niet aangepast. Dag- en cumulatieve COP/EER kunnen daardoor bij bestaande metingen nog afwijken van de herberekende Resultaten. In de grafiektooltip staan alleen elektrisch verwarmen en elektrisch koelen.

Voor COP in Resultaten wordt elektrisch verwarmen berekend als totaal min koelen, ook voor opgeslagen historie. Hiermee telt eerder niet-toegerekende pomp/standby mee zonder de opgeslagen gegevens te wijzigen. Achteraf is niet betrouwbaar te bepalen welk deel daarvan bij koelen hoorde.

Wil je eerdere dagtotalen uit de Quatt-app meenemen? Zie [CiC-historie overzetten](cic-historie.md) voor de download en importstappen.

## Energie

`Energie` geeft inzicht in vermogen en rendement. Gebruik dit vooral om richting te krijgen, niet als gecertificeerde energiemeter.

Voorbeelden:

- elektrisch vermogen van de warmtepomp;
- thermisch vermogen;
- COP bij verwarmen;
- EER bij koelen, als koeling actief en ondersteund is;
- dag- en totaalwaarden wanneer die entiteiten beschikbaar zijn.

### Elektrisch vermogen

Het elektrische vermogen is een schatting op basis van spanning, stroom en
ventilatorsnelheid. De circulatiepomp telt mee vanaf 4 W geldige pompfeedback
wanneer het pomprelais actief is. V1.x en V2 gebruiken de laatst ontvangen
meetwaarden en vullen ontbrekende waarden met nul in. Tot de buitenunit
is herkend toont het elektrisch vermogen 0 W. De vermogensbegrenzing,
energietellers, overzichtstrend en COP/EER gebruiken voor V2 een geldige
meting.

Ingeschakelde verwarmingen voegen per buitenunit het volgende toe:

| Buitenunit | Bodemplaat-/afvoerverwarming | Carterverwarming |
| --- | ---: | ---: |
| V1 / V1.5 | 150,06 W | 40 W |
| V2, oud en nieuw model | 280 W (2 × 140 W) | 33,62 W |

V2 heeft twee parallel geschakelde heaters achter hetzelfde relais. De
aanduiding `Bottom plate heater` geldt daar voor beide elementen samen.
Zie [Bodemplaatverwarming](../bodemplaatverwarming.md) voor de aansturing.

Oudere OpenQuatt-versies telden bij V2 slechts 140 W voor deze heatergroep.
De correctie verhoogt het geschatte verbruik met 140 W per buitenunit zolang
de heaters actief zijn; bij dezelfde warmteafgifte wordt de COP daardoor lager.
De extra 140 W wordt niet achteraf aan opgeslagen energie toegevoegd.

### Historische energiekosten

Kies **€** bij **Verbruik → Resultaten** voor de kosten van de geselecteerde
periode. Bij [Tarieven en kosten](instellingen.md#tarieven-en-kosten) kun je
historische prijzen toepassen. OpenQuatt vermenigvuldigt de geregistreerde
stroom per dag met de opgeslagen oude prijs. Een wijziging van het huidige
tarief heeft geen invloed op deze bedragen.

OpenQuatt bewaart het vaste stroomtarief en de ketelinstellingen zodra de
controller een betrouwbare lokale dagwissel ziet. Na de volgende dagwissel
krijgt de afgesloten dag daarmee automatisch kosten. Eén tarief geldt voor
de hele dag. Een wijziging gaat bij de volgende vastgelegde dag in, ook bij
zomer- of wintertijd. Een gewisselde of onzekere ketelbron krijgt die dag
geen ketelschatting.

Een schone herstart kan de vastgelegde instelling hervatten. Bij een
onverwachte uitval, een onbetrouwbare klok of ontbrekend tarief kan het
bedrag uitblijven. Gebruik het historische formulier voor oudere, volledige
dagen die nog een bruikbare meting en passende bron hebben.

Voor gas rekent OpenQuatt met 8,79 kWh nuttige warmte per m³, op basis van
9,77 kWh per m³ en circa 90% ketelrendement. De kaart toont geschatte m³ en
kosten uit opgeslagen ketelwarmte. Zonder bruikbare ketelwarmte volgt geen
schatting. Bij e-cv gebruikt OpenQuatt de oude stroomprijs en rekent het
met 100% omzetting van stroom in warmte. Die informatieve schatting blijft
buiten de totale kosten, omdat er geen aparte e-cv-stroommeting is.

De grafiek stapelt stroom en gas waar beide op dezelfde periode beschikbaar
zijn. Een dagwaarde voor gas blijft op dagniveau. Een streepje staat voor
een ontbrekend bedrag. Het totaal telt de beschikbare kosten op.

Een energie-export met dagen bevat de toegepaste vaste stroomprijzen en
ketelschattingen. Bij herstel koppelt OpenQuatt een vaste prijs alleen aan
een volledige dag met dezelfde geregistreerde stroomhoeveelheid. Het
Q-archief biedt plaats aan maximaal 2.048 ketelschattingen, één per dag.

## Verder

- [Overzicht van de web-app](../web-app.md)
- [Problemen oplossen](../problemen-oplossen.md)
