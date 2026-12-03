# Patent lens candidates

Research list for the patent-lens batches. One row per lens. Nothing here is transcribed yet.

## Method and limits of this research pass

- The pinned OpticsDatabase commit is `1b007269eda014b9e4d23670d5d5d7dd2dfe6de5` (`PINNED_COMMIT` in `tools/optics/convert_lenses.py`). Its 986 lenses are stored in `Gui/Resources/Optics/lenses.zmx.gz`, one `#LENSID <vendor>/<name>` block per lens, with the patent and example in the block's `NAME` line (for example `NAME US 2007/0236805 Example 4 (Arri Zeiss Master Prime T1.3 100mm)`). The DB column below says which designs are already there.
- Only web search was usable. Fetching patent pages, Espacenet and lens-history sites failed from this host, so no patent full text was read. Every patent number and example number below therefore needs a check against the patent text before transcription. Numbers marked `recall` come from memory and have no retrieved source.
- Status values: `confirmed` (a source states the patent covers the product), `likely` (a cited source ties the patent or design family to the product, not explicitly), `excluded` (no usable patent example identified, no tying source, a surface type beyond the supported set, or a paywall/licence reason; the reason is in Notes).
- Surface types are what the design needs: spherical, aspheric, cylinder, biconic, toroidal, freeform. Anything not marked otherwise is spherical only (not yet read from the patent text).
- Focal length and f-number are the target product values; the patent example's EFL and f-number are read at transcription and must land within 2% and 5%.
- Source keys are expanded in the Sources section.

## Intro designs (19)

| ID | Product | Patent / example | Status | Tie (why this patent is this product) | f (mm) / F# | Surfaces | DB | Sources | Notes |
|---|---|---|---|---|---|---|---|---|---|
| I1 | Double-Gauss 50/2 | none specific | likely | Generic design; the DB already holds f/2 Gauss 50 mm designs | 50 / 2 | spherical | covered: `Leica/Leica Summicron-M 50mm F2 v5`, `Leica/Leica Summicron R 50mm f2`, `Zeiss/Zeiss Planar T f1.4 50mm` (US 3,874,771 Ex 5) | DB | Recommend closing as covered by existing copies; no new file. |
| I2 | Cooke Speed Panchro 50/2 | GB 157,040 (Lee, Opic, f/2 Double-Gauss derivative); US 1,955,591 (Speed Panchro, 1930, number as printed by Cooke) | likely | Cooke history cites GB 157040A for the Series O/Opic and US 1955591A for the Speed Panchro; Wikipedia credits Lee | 50 / 2 | spherical | no | S1 S2 S3 | Example numbers unknown. Cooke's own dates disagree (1920, 1921, 1930). Gordon Cook's post-1948 redesigns of the Speed Panchro have no patent found. Read both patents; pick the one whose example is a 50 mm f/2. |
| I3 | Petzval 100/3.4 | none (1840 Voigtländer design; AT 10570 of 1857 covers the second combination only) | excluded | No patent example for a 100/3.4. Textbook prescriptions (Kingslake) are a book source, not a patent | 100 / 3.4 | spherical | no | S19 | Needs a user decision: a later Petzval-type patent (portrait or projection lens) with a retrievable example, or drop. |
| I4 | Helios-44 58/2 | Biotar (Merté, Zeiss) patent number not found | excluded | Helios-44 is a Biotar copy (Wikipedia, review sites); no Biotar patent number found in this pass | 58 / 2 | spherical | no (see I17) | S14 | Search DEPATISnet/Espacenet for Merté/Zeiss 1926-1927. One Biotar patent would serve I4 and I17; Helios-44 is the same 6-element Gauss scaled to Soviet glass. |
| I5 | Kodak Aero-Ektar 178/2.5 | not found | excluded | No patent located for the 7 in f/2.5 (7 elements in 4 groups per listings) | 178 / 2.5 | spherical | adjacent only: `Kodak/Kodak Aero Ektar 153mm F3.5` (US 2,983,193 Ex 1) is a different lens | S31 | Search Eastman Kodak 1940-1943 (Kingslake, Lee). If found, it is a distinct design from the 153 mm. |
| I6 | Zeiss Sonnar 50/1.5 | US 2,186,621 Ex 1 | likely | DB names it `Zeiss Sonnar 50mm F1.5 Opton Contax` | 50 / 1.5 | spherical | duplicate: `Zeiss/Zeiss Sonnar 50mm F1.5 Opton Contax` | DB | Not duplicated. |
| I7 | Canon 50/1.2 (1956, LTM) | not found | excluded | Canon design credited to Itō Hiroshi (wiki), seven-element Gauss derivative; no patent number found | 50 / 1.2 | spherical | adjacent only: `Canon/Canon FD50mm f1.2L`, `Canon/Canon RF50mm F1.2 L USM` are different lenses | S15 | Search J-PlatPat and US filings 1955-1957. |
| I8 | Zeiss Tessar 50/2.8 | FR 1.066.698 Ex 1 | likely | DB names it `Zeiss Tessar f2.8 50mm` | 50 / 2.8 | spherical | duplicate: `Zeiss/Zeiss Tessar f2.8 50mm` | DB | Not duplicated. The original 1902 f/6.3 Tessar (US 721,240, recall) is a slower distinct design and optional. |
| I9 | Trioplan-type triplet 100/2.8 | Meyer Trioplan patent not found; Taylor/Cooke triplet US 540,768 (recall) | likely | Cooke history and hyperphysics describe the Cooke triplet as the basis of the type | 100 / 2.8 | spherical | adjacent only: `Steinheil/Steinheil 50mm F3.5 Triple-Anastigmat Cassar Series 0` (DE 434 759) | S17 S30 | Use a triplet patent example scaled to 100 mm only if its f-number reaches about 2.8. The Meyer Trioplan itself has no patent found. |
| I10 | Wide-angle 22/2.8 | none specific | likely | Generic design; the DB holds many f/2.8 wides | 22 / 2.8 | spherical, aspheric | covered: `Canon/Canon EF20mm f2.8 USM`, `Zeiss/Zeiss Distagon T f2.8 25mm Contax`, `Leica/Leica Elmarit-R 28mm F2.8` | DB | Recommend closing as covered. |
| I11 | Telephoto 250/5.6 | none specific | likely | Generic design; the DB holds f/5.6 telephotos | 250 / 5.6 | spherical | covered: `Canon/Canon FD300mm f5.6 SSC`, `Canon/Canon EF400mm f5.6L USM`, `Leica/Leica Telyt 400mm F5 (Wetzlar 1957)` | DB | Recommend closing as covered. |
| I12 | Meyer Kino-Plasmat 100/2 | Rudolph Plasmat patents (1918) not found | excluded | Plasmat by Rudolph, 1918; Kino-Plasmat is the fast cine form (Wikipedia, Meyer history) | 100 / 2 | spherical | no | S17 | No 100 mm f/2 example found. Search DE/GB/US filings by Rudolph, Hugo Meyer, 1918-1925. |
| I13 | Kapella 100/1.0 | US 2,012,822 Ex 1 | likely | DB names it `Kapella 100mm F1` | 100 / 1.0 | spherical | duplicate: `Kapella/Kapella 100mm F1` | DB | Not duplicated. |
| I14 | Tair-11 135/2.8 | none found (Soviet certificate unknown) | excluded | Retail and wiki sources only; scheme given as 4 elements in 3 groups, unverified | 135 / 2.8 | spherical | no | S18 | Search RU/SU certificates (FIPS). Blades set to 20 per P2.T1 when transcribed. |
| I15 | Jupiter-9 85/2 | Zeiss Sonnar 85/2 patent not found | excluded | Sold as a Zeiss 85/2 Sonnar copy; disputed on forums; no patent number | 85 / 2 | spherical | adjacent only: `Zeiss/Zeiss Olympia-Sonnar 180mm F2.8 Contarex` | S29 | Search Zeiss (Merté/Zeiss Jena) 85 mm f/2 Sonnar patents 1932-1940. |
| I16 | Voigtländer Heliar 100/4.5 | DRP 124,934 (Harting, 1900); US 716,035 (1902) | likely | A Heliar history page names US 716,035; a forum thread names DRP 124934 (Kingslake cited) | 100 / 4.5 | spherical | adjacent only: `Cosina/Cosina Voigtlander Heliar 210mm F4.5` (US 2,645,154 Ex 1, the 1949 Color-Heliar family) | S16 | The 1900 Heliar is a distinct design from the 1949 type; the history page is a single unreviewed monograph, so confirm the numbers. |
| I17 | Zeiss Biotar 50/1.4 | Biotar patent number not found | excluded | Biotar designed by Merté (1927); no patent number found | 50 / 1.4 | spherical | adjacent only: `Kodak/Kodak Ektar 52mm F1.5` (US 2,397,565) is not tied to the Biotar by any source | S14 | See I4. The Biotar's production focal length is 58 mm at f/2 (and f/1.5); the 50/1.4 in the intro may mean a patent example, confirm when the patent is found. |
| I18 | Meyer-Optik Orestor 135/2.8 | DE 1 282 311 B Ex 1 | likely | DB names it `Meyer Optik Gorlitz 135mm F2.8 Orestor` | 135 / 2.8 | spherical | duplicate: `Meyer/Meyer Optik Gorlitz 135mm F2.8 Orestor` | DB | Not duplicated. Blades set to 15 per P2.T1 when metadata is added. |
| I19 | Goerz 100/1.9 Primoplan type | Primoplan (Schäfter, Meyer) patent not found | excluded | Meyer Primoplan is a 1930s Meyer design (Schäfter); no Goerz link or patent found | 100 / 1.9 | spherical | no | S28 | Intro says "Goerz"; sources say Meyer. Search Meyer/Schäfter DE filings 1934-1938. |

## Zeiss cine families

| ID | Product | Patent / example | Status | Tie | f (mm) / F# | Surfaces | DB | Sources | Notes |
|---|---|---|---|---|---|---|---|---|---|
| Z1 | Zeiss Super Speed (18-85 mm, T1.3) | candidates already in the DB: US 3,874,771 Ex 5 (Planar 1.4/50), US 3,915,558 Ex 8 (Distagon 1.4/35) | likely | Super Speeds are Planar and Distagon lenses (Zeiss history, rental and cinelenswiki pages); no source ties these two patents to the Super Speed barrels | 50 / T1.3; 35 / T1.3 | spherical | duplicate designs: `Zeiss/Zeiss Planar T f1.4 50mm`, `Zeiss/Zeiss Distagon T f1.4 35mm Contax` | S24 S23 | The cine lens would repeat a DB design under a cine name. Needs a user decision: alias, or skip. Other Super Speed focal lengths have no patent identified. |
| Z2 | Zeiss Standard Speed (T2.1) | none identified | excluded | Planar 50 and Distagon wides (rental pages); no patent tying found | 50 / T2.1 | spherical | adjacent: `Zeiss/Zeiss Distagon T f2 28mm Contax` (DE 2359156 Ex 12), `Zeiss/Zeiss Planar 2.880` | S25 | Search the Contarex Planar 50/2 patent. |
| Z3 | Zeiss/ARRI Ultra Prime (8R-180, T1.9-2.1) | none identified | excluded | ARRI data: 20 mm Distagon, 85 mm Planar; Zeiss catalog names Floating Elements; no patent number | 20 / T1.9; 85 / T1.9 | spherical, aspheric | no | S5 | Search Carl Zeiss / ARRI 1996-1999 floating-element and retrofocus filings. |
| Z4 | Zeiss/ARRI Master Prime, other focal lengths | US 2007/0236805, examples other than Ex 4 | likely | DB names Ex 4 `Arri Zeiss Master Prime T1.3 100mm`; Zeiss says the product uses patented Dual Floating Elements, no number | 12-150 / T1.3 | spherical, aspheric | partial duplicate: Ex 4 (100 mm) is in the DB; other examples may add focal lengths | S6 DB | Read the application for its example list; ship only focal lengths not in the DB. |
| Z5 | Zeiss Supreme Prime (15-200, T1.5-1.9) | design patents only (US D873327, US D884057) | excluded | Zeiss patent page lists design patents for the product, no optical patent | 21-100 / T1.5 | n/a | no | S4 | No optical example. |
| Z6 | Zeiss Supreme Prime Radiance | US 11,202,020 | likely | Zeiss patent page lists it against Radiance | 21-100 / T1.5 | spherical | no | S4 | Not in the intro. The patent may describe coating or flare control, not a prescription: check. |
| Z7 | Zeiss DigiPrime Distagon 40 mm T1.6 | US 2003/0189767 Ex 1 | likely | DB names it `Zeiss DigiPrime Distagon T1.6 40mm` | 40 / T1.6 | spherical, aspheric | duplicate: `Zeiss/Zeiss DigiPrime Distagon T1.6 40mm` | DB | Not duplicated. |
| Z8 | Zeiss/ARRI Master Anamorphic | US 8,858,099 | confirmed | Zeiss patent page lists US 8858099 against Master Anamorphic MA | 35-135 / T1.9, squeeze 2x | cylinder (assumed) | no | S4 | Zeiss and ARRI developed the line together, assignee unconfirmed. The patent's content is unread: it may not hold a lens prescription. 15-blade iris per Zeiss. |

## Cooke and other spherical cine lenses

| ID | Product | Patent / example | Status | Tie | f (mm) / F# | Surfaces | DB | Sources | Notes |
|---|---|---|---|---|---|---|---|---|---|
| C1 | Cooke Ultra Speed Panchro f/1.4 | US 1,779,257 (Lee, filed 1927) | likely | Cooke history says Lee's 1927 US patent became the f/1.4 Ultra Speed Panchro | 25-50 / 1.4 | spherical | no | S1 S2 | Patent number is as Cooke prints it. |
| C2 | Cooke S4 / S4i | none found | excluded | Cooke IP page lists trademarks and the /i patent only | 18-100 / T2.0 | spherical, aspheric | no | S26 | US 8,079,723 is the /i electronic data protocol, not optics. The S4 design earned an Academy award but no patent number surfaced. |
| C3 | Cooke S5/i | none found | excluded | A dealer page calls the S5/i optics "patented", no number | 18-135 / T1.4 | spherical, aspheric | no | S26 | Search Cooke Optics Ltd 2008-2012. |
| C4 | Cooke S7/i | none found | excluded | none | 16-180 / T2.0 | spherical, aspheric | no | S26 | Not searched beyond the Cooke IP page. |
| C5 | Leica Summilux-C, other focal lengths | US 8,508,864 (Neil), examples other than Ex 2 | likely | Neil told Leica Report that one patent-pending design covers the range; the patent is for a fixed-focal cine lens; no source states the number outright | 16-135 / T1.4 | spherical, aspheric | partial duplicate: Ex 2 is `Leica/Leica Summilux C 40mm T1.4` | S10 DB | Assignee is ACM Projektentwicklung GmbH, not Leica Camera AG; verify the family. Ship only focal lengths not in the DB. |
| C6 | Leica Summicron-C 40 mm | DE 2222892 Ex 3 | likely | DB names it `Leica Summicron-C 40mm F2` | 40 / T2 | spherical | duplicate: `Leica/Leica Summicron-C 40mm F2` | DB | Not duplicated. |
| C7 | Canon K35 | none found | excluded | Cinelenswiki: developed from scratch, dual floating group, modified retrofocus; other sites say FD-derived. No patent number | 24-85 / T1.3-1.4 | spherical, aspheric | no | S11 | Search Canon/Cinema Products filings 1972-1976. |
| C8 | Panavision Primo | none found | excluded | Panavision credits its own optical group; Primo V is "patent pending", no number | 17.5-150 / T1.9 | spherical | no | S12 | Search Panavision filings 1989-1993. |
| C9 | Schneider Cine-Xenon 25/1.4 | US 3,005,379 Ex 1 | likely | DB names it `Schneider Cine-Xenon 1.4 / 25` | 25 / 1.4 | spherical | duplicate: `Schneider/Schneider Cine-Xenon 1.4  25` | DB | Not duplicated. |
| C10 | Schneider Cinegon 10 mm and 6.5 mm | US 3,038,379 Ex 1; DE 927,540 Ex 1 | likely | DB names them `Schneider Cinegon 1.8 / 10`, `Schneider Cinegon 1.9 / 6.5` | 10 / 1.8; 6.5 / 1.9 | spherical | duplicate: both are in the DB | DB | Not duplicated. |

## Anamorphic designs

| ID | Product | Patent / example | Status | Tie | f (mm) / F# | Surfaces | DB | Sources | Notes |
|---|---|---|---|---|---|---|---|---|---|
| A1 | Cooke Anamorphic/i primes | US 9,341,827 (Neil, Cooke Optics Ltd); continuation US 10,078,201; application US 2014/0300973 | likely | Cooke Optics is the assignee; the embodiment is a medium-fast, moderately wide anamorphic prime; Cooke's blog ties the product line to the family | about 32-40 / T2.3, squeeze 2x (1.8x for the FF/i line) | cylinder (anamorphic group of X and Y cylinders), spherical | no | S7 S8 S9 | Claims: negative spherical group, anamorphic group, positive spherical group. The 2016 continuation application of the same family is in S9. |
| A2 | Patent-only anamorphic: US 2,944,464 (three-cylinder negative front member, f -74.74 mm) | US 2,944,464 | excluded | No product tie found | n/a | cylinder | no | S20 | Could ship named as an anamorphic adapter if the user allows a patent-only row. |
| A3 | Patent-only anamorphic: US 2,702,493 (cylindrical lens construction) | US 2,702,493 | excluded | No product tie found | n/a | cylinder | no | S20 | As A2. |
| A4 | Panavision anamorphic imaging: US 2017/0192210 (about 1.34x for digital imagers) and US 7,085,066 / EP 1733280 (three-perf imaging system) | those numbers | excluded | Panavision filings; not tied to a named product | n/a | cylinder, possibly biconic or toroidal | no | S20 | Needs a user decision on patent-only rows; check which example is a complete lens. |
| A5 | Panavision C-series anamorphic (1968) | none found | excluded | none; Panavision's 1954 patent (Gottschalk/Wallin) covers a prismatic projection system | 35-150 / T2.8, 2x | cylinder | no | S12 | A prism system also needs a surface type outside the supported set. |
| A6 | Panavision E-series and G-series / Primo anamorphic | none found | excluded | none | 28-200 / T2, 2x | cylinder | no | S12 | Search Panavision filings 1980-1990 and 2005-2007. |
| A7 | Kowa Cine Prominar anamorphic | none found | excluded | Rental and review sites only; front-anamorphic 2x, 40/50/75/100 mm sets | 40-100 / T2.3-2.8, 2x | cylinder | no | S21 | Search JP filings 1965-1975. |
| A8 | Hawk (Vantage) V-Lite / Hawk 65 anamorphic | none found | excluded | none | 28-250 / T2.2, 2x/1.3x | cylinder | no | S21 | |
| A9 | LOMO Round Front anamorphic | none found | excluded | none | 35-100 / T2.5, 2x | cylinder | no | S21 | Search SU certificates. |
| A10 | Atlas Orion anamorphic | none found | excluded | none | 32-65 / T2, 2x | cylinder | no | S21 | |
| A11 | Bausch & Lomb CinemaScope lens (Baltar-based) | US number not found | excluded | Sources say B&L's later design was patented and combined prime and anamorphic elements | 35-100 / 2.5, 2x | cylinder | no | S22 | Search Bausch & Lomb 1953-1955. |
| A12 | Chrétien Hypergonar (cylindrical front adapter) | patent number not found | excluded | Wikipedia and Google Arts: Chrétien patent from 1926-1927, lapsed before CinemaScope | n/a | cylinder | no | S22 | Dates for the patent differ by source. Public-domain status is likely: confirm with the number. |

## Totals

49 rows: 1 confirmed, 20 likely, 28 excluded.

- Intro designs: 19 rows (I1-I19): 10 likely (including the DB duplicates and generic designs covered by existing copies), 9 excluded.
- Exact duplicates of OpticsDatabase lenses (not to be re-transcribed): I6 Sonnar 50/1.5, I8 Tessar 50/2.8, I13 Kapella, I18 Orestor, Z7 DigiPrime 40, C6 Summicron-C 40, C9 Cine-Xenon 25, C10 Cinegon 10 and 6.5. Partial duplicates (same patent, extra examples possible): Z4 Master Prime, C5 Summilux-C. Design repeats under another name: Z1 Super Speed, I1, I10, I11.
- Anamorphic rows: Z8 and A1-A12; designs with a retrievable patent: Z8, A1, and the patent-only A2-A4.
- Decisions for the user: patent-only anamorphic rows (A2-A4), Super Speed as a cine alias of DB designs (Z1), closing I1/I10/I11 as covered, I3 Petzval source, and how hard to chase the excluded rows whose patents were not located (a retrieval pass with patent full-text access is needed).

## Sources

- S1: https://cookeoptics.com/news-and-events/the-history-of-panchro-part-1/
- S2: https://cookeoptics.com/?p=24636, https://cookeoptics.com/cooke-history/, https://www.fdtimes.com/wp-content/uploads/2013/01/Cooke-Book-2013-FDTimes.pdf
- S3: https://en.wikipedia.org/wiki/Horace_William_Lee
- S4: https://www.zeiss.com/photonics-and-optics/us/cinematography/service/patents.html
- S5: https://arri.com/en/cine-lenses/arri-zeiss-fujinon-lenses/legacy/ultra-prime-lenses/arri-ultra-prime-lenses-technical-data
- S6: https://www.zeiss.com/photonics-and-optics/us/cinematography/lenses/master-prime-lenses.html
- S7: https://patents.google.com/patent/US9341827
- S8: https://patents.google.com/patent/US20140300973
- S9: https://uspto.report/patent/app/20160170186, https://www.9235.net/patent/US10078201B2.html
- S10: https://www.9235.net/patent/US8508864B2.html, https://www.fdtimes.com/pdfs/articles/leica/Leica_Report_10-10HighRezPrint.pdf
- S11: https://mail.cinelenswiki.com/lens:canonk-35mki35mmt1.4
- S12: https://www.panavision.com/about/history-awards, https://en.wikipedia.org/wiki/Panavision, https://www.panavision.com/products/g-series-anamorphic-prime-lenses
- S14: https://en.wikipedia.org/wiki/Helios-44, https://casualphotophile.com/2019/02/13/carl-zeiss-jena-biotar-58mm-f-2-lens-review/
- S15: https://lens-db.com/canon-50mm-f12-lsm-1956, https://camerapedia.fandom.com/wiki/Canon_39mm_screw_lenses
- S16: https://lensvisualizer.pages.dev/articles/heliar-history, https://www.largeformatphotography.info/forum/archive/index.php/t-134385.html
- S17: https://en.wikipedia.org/wiki/Plasmat_lens, https://www.meyer-optik-goerlitz.com/en/history/
- S18: https://en.wikipedia.org/wiki/Tair_(lens)
- S19: https://en.wikipedia.org/wiki/Petzval_lens
- S20: https://patents.google.com/patent/US2944464, https://patents.google.com/patent/US2702493, https://patents.google.com/patent/US20170192210A1/en, https://patents.google.com/patent/EP1733280A4/en
- S21: https://www.sharegrid.com/lens-sets/kowa-cine-prominar-anamorphic, https://www.cinelenswiki.com/mfg:kowa
- S22: https://en.wikipedia.org/wiki/CinemaScope, https://widescreenmuseum.com/widescreen/wingcs1.htm
- S23: https://patents.google.com/patent/US3915558A/en, https://uspto.report/patent/grant/3,874,771
- S24: https://www.keslowcamera.com/gear/zeiss-super-speed-primes/, https://cinelenswiki.com/_export/xhtml/lens:zeisssuperspeedplanar50mmt1.3mkii
- S25: https://www.keslowcamera.com/gear/zeiss-standard-speed-primes/
- S26: https://cookeoptics.com/cooke-optics-ip, https://cined.com/cooke-s4-and-s4-i-lenses-discontinued-end-of-an-era
- S28: https://www.meyer-optik-goerlitz.com/en/lens-archive/primoplan-58-f1.9-archive
- S29: https://kamerastore.com/products/kmz-85mm-f2-jupiter-9-contax-kiev
- S30: https://en.wikipedia.org/wiki/Cooke_Optics, https://www.hyperphysics.gsu.edu/hbase/geoopt/mulens.html
- S31: https://kamerastore.com/products/kodak-178mm-f2-5-7-aero-ektar-5x5-1
- DB: `Gui/Resources/Optics/lenses.zmx.gz` at the pinned OpticsDatabase commit
