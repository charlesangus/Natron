# Cinema and vintage lens candidates

This is the approval list for M478 - Cinema And Vintage Lens Prescriptions. Each row is a lens we could transcribe, reconstruct or exclude. Nothing listed here has been transcribed yet.

## 1. Method and limits

**What was read**
- Full patent texts and PDFs, from Google Patents and the USPTO image server (IF1).
- Soviet patents, from the FIPS register (IF2).
- von Rohr, *Theorie und Geschichte des photographischen Objectivs* (1899), which is public domain.
- The Yakovlev 1970/71 and GOI 1963 Soviet lens catalogues (NS-P10, NS-P11).
- Manufacturer spec sheets and brochures, FDTimes articles and cinelenswiki pages.

**What was blocked**
- Espacenet returned 403.
- DEPATISnet refused scripted downloads. DRP texts were read from OCR, and a manual PDF fetch is still needed where a row says so.
- J-PlatPat could not be reached.
- Paywalled books and papers are cited but not used as data: Laikin, Smith, Kingslake, SMPTE papers and Optica papers.
- Google Patents rate-limited some fetches. Those rows name the PDF page instead.

**Confidence**

| Value | Meaning |
|---|---|
| `confirmed` | A maker or historical source names this patent (or this example) as the product. |
| `likely` | The inventor, assignee, date, type and specs match, but no source names the product. Some rows rest on a spec match only; their notes say so. |
| `reconstructed` | A plausible design, fitted to published specs or diagrams starting from a seed design. It is not the maker's prescription. Recorded with `basis:` and `method:` metadata (P2.T5). |
| `excluded` | Not shipped. The reason is given. |

**Naming** (user decision)
- Patent and published lenses: "Master Prime 50mm T1.3 (patent)".
- Reconstructions: "Kowa-style Prominar 50mm T2.3 (reconstruction)".

**Tolerance.** A transcription passes when its traced EFL is within 2% and its F# within 5% of the values the patent states. Where the patent states no F#, the stop is sized from the product T-stop, and the notes say so.

**Scope**
- Zoom lenses are outside this milestone, because the database has no multi-configuration support. Section 5, item 1 covers them.
- Focus is modelled by shifting the image plane only. Moving groups are a follow-up.
- Supported surfaces: spherical, even asphere, X/Y cylinder, biconic and toroidal. Freeform surfaces are excluded.
- Squeeze is fY/fX.

## 2. Transcribe from patents and published prescriptions

Column key:
- **Tie:** what links the patent to the product, with source keys.
- **Stated:** the EFL / F# / squeeze given in the source.
- **Surfaces:** refracting surface count and surface types.
- **Legibility:** how readable the table is, and on which PDF page.
- **DB:** whether the database (pinned OpticsDatabase commit, 986 lenses) already has the lens.

### 2.1 Vintage

| ID | Product / display name | Source | Conf. | Tie | Stated | Surfaces | Legibility | DB | Notes |
|---|---|---|---|---|---|---|---|---|---|
| I2 | Cooke Speed Panchro 50mm f/2 (patent) | US 1,955,591 (Lee, 1934), single example | confirmed | S1 SI1 | f = 1 in, F/2, 35° | 10, sph; 6 elements in 4 groups | clean, p.3 | new | Designed at 25 mm for 16 mm film; scale it to 50. Glass is given as nD/V plus Chance number; one glass is new (1.6437/48.3). Same patent as C14 (decision 11). |
| I5 | Kodak Aero-Ektar 178mm f/2.5 (patent) | US 2,343,627 (Aklin, 1944) | confirmed | S31 SI5 | 100, f/2.5 | 11, sph; 7 elements in 4 groups | clean, p.1 | new | Scale to 178. The DB 153/3.5 is a different lens. |
| I7 | Canon 50mm f/1.2 (1956) (patent) | US 2,836,102 (Ito, 1958) Ex 2 | likely | S15 SI6 SI7 | 100, F1.2, 2w 40° | 12, sph; 7 elements in 5 groups | clean, p.3 | new | Scale to 50. |
| I9 | Meyer Trioplan-type 100mm f/2.8 (patent) | US 2,298,090 (Warmisham, 1942) Ex III | likely (family) | S17 S30 IF1 IF3 | 1.000, F/2.7 | 6, sph | clean, p.2 | new | No stop is given; put it in the rear air space. Alternatives: US 2,721,501 (Bertele, 1:2.8, 7 surfaces) or US 2,279,372 Ex V/VI (f/3.5). Decision 9. |
| I12 | Meyer Kino-Plasmat 100mm f/2 (patent) | DRP 401,630 (Rudolph, 1924) Ex III | likely | S17 SI8 | 1:2 | 10, sph; 6 lenses | noisy OCR | new | Glass is given as nD/nG' only, so V is derived. Needs a manual DEPATISnet PDF. Not shipped: replaced by the NS-R9 reconstruction. |
| I15 | Zeiss Sonnar 85mm f/2, Jupiter-9 ancestor (patent) | US 1,998,704 (Bertele, 1935) Ex I | likely (family) | S29 SI3 IF1 IF4 | 100, 1:2 | 9, sph; 6 lenses | clean, p.2 | new | Jupiter-9 is 7 elements in 3 groups, so this is a stand-in. The stop is not stated. Decision 9: ship it as a patent lens, or use it only as the NS-R3 seed. |
| I16 | Voigtländer Heliar 100mm f/4.5 (patent) | US 716,035 (Harting, 1902) = DRP 124,934 | likely | S16 SI11 | 100, aperture 25 (f/4); 1:4.5 cited | 10, sph; 5 lenses | clean | new | Glass nD/nG' only. The stated f/4 passes the tolerance; f/4.5 (the cited product speed) is 12% slower, so it needs a deliberate stop-down (decision 9). |
| I17 | Zeiss Biotar 50mm f/1.4 (patent) | US 1,786,916 (Merté) Ex 2 = DRP 485,798 | confirmed | SI2 SI3 SI4 S14 | 100, 1.4 | 10, sph | clean, p.2 | new | Scale to 50. Also the seed for Helios-44 (NS-R2). |
| I19 | Goerz Primoplan-type 100mm f/1.9 (patent) | DRP 428,825 (Goerz, 1925) | likely | S28 SI12 | 100, 1.9 | 9, sph; 5 lenses | noisy OCR | new | Glass is given as Goerz codes plus nD/nG'. The OCR lost the sign of r3, so a manual DEPATISnet PDF is needed. Not shipped: replaced by the NS-R10 reconstruction. |
| I20 | Tair-3 300mm f/4.5 (patent) | SU 78122 (Volosov, GOI 1944) Ex 3 | likely | SI9 SI10 IF2 | 300, 1:4.5, 2w 8° | 6, sph | scan, FIPS p.2 | new | Radii are printed unsigned; take the signs from Fig. 3. F-1 glass comes from the GOST catalogue. The stop is not stated. Ex 1 is complete but covers a 22° field. Decision 9. |
| NS-P1 | Petzval Portrait 100mm f/3.4 (published) | von Rohr 1899 | likely | S19 NSS1 | 100 (traced 99.93), f/3.4 | 6 + stop, sph | clean | new | Public-domain textbook data. Glass is n 1.517/1.575 with V 59/41 inferred. Signs inferred. Stop diameter 23.15. Replaces I3. |
| I18 | Orestor 135mm f/2.8 | DB | confirmed | DB | | | | duplicate | Add `blades: 15` metadata only. |
| I1, I10, I11 | Double-Gauss 50/2, wide 22/2.8, tele 250/5.6 | DB | | | | | | covered | Closed. I11 is an exact match for the DB Sonnar Superachromat 250/5.6. |
| I6, I8, I13 | Sonnar 50/1.5, Tessar 50/2.8, Kapella | DB | | | | | | duplicate | Closed. |

### 2.2 Zeiss cine

| ID | Product / display name | Source | Conf. | Tie | Stated | Surfaces | Legibility | DB | Notes |
|---|---|---|---|---|---|---|---|---|---|
| Z4 | Master Prime 50mm T1.3 (patent) | US 2007/0236805 A1 Ex 1 (Klein, Noffke, Gaengler) | likely | S6 DB | 49.99, F# not stated | 23 + stop S17; asphere S15 | clean, p.3 | new | Stop from T1.3. Ex 4 (100 mm) is already in the DB, which supports the tie. |
| Z9 | Master Prime 65mm T1.3 (patent) | same, Ex 2 | likely | S6 DB | 65.00 | 24 + stop S16; asphere S23 | clean, p.5 | new | Row 27 is missing from the table. The source says both 13 and 14 lenses; count them during transcription. |
| Z10 | Master Prime 75mm T1.3 (patent) | same, Ex 3 | likely | S6 DB | 74.98 | 21 + stop S14; asphere S15 | clean, p.7 | new | L4 is CaF2-class glass (1.43876/94.99). |
| Z11 | DigiPrime 20mm T1.6 (patent) | US 2003/0189767 A1 Ex 2 (Achtner et al.) | likely | DB CS8 | 20.10 | 34 rows, stop S18 | OCR OK | new | Keep the 2/3-inch HDTV prism block (33.0 mm nd 1.60863 + 13.2 mm nd 1.51682). The DB DigiPrime 40 confirms the patent family. |
| Z12 | DigiPrime 14mm T1.6 (patent) | same, Ex 3 | likely | DB CS8 | 13.98 | 35 rows, stop S17 | OCR OK | new | Prism block as for Z11. |
| Z13 | DigiPrime 10mm T1.6 (patent) | same, Ex 4 | likely | DB CS8 | 10.01 | 38 rows, stop S20 | OCR OK | new | Prism block as for Z11. |
| Z14 | DigiPrime 7mm T1.6 (patent) | same, Ex 5 | likely | DB CS8 | 7.05 | 44 rows, stop S25 | OCR OK | new | Prism block as for Z11. |
| Z15 | DigiPrime 5mm T1.9 (patent) | same, Ex 6 | likely | DB CS8 | 5.20 | 40 rows, stop S23; asphere S2 | OCR OK | new | Prism block as for Z11. |
| Z7 | DigiPrime 40 | DB | | | | | | duplicate | Closed. |

### 2.3 Cooke and other spherical cine

| ID | Product / display name | Source | Conf. | Tie | Stated | Surfaces | Legibility | DB | Notes |
|---|---|---|---|---|---|---|---|---|---|
| C14 | Cooke Speed Panchro 25mm f/2 (patent) | US 1,955,591 (Lee) | confirmed | S1 SI1 | 1 in, F/2 | 10 + stop, sph | clean, p.3 | new | 16 mm cine lens at its native focal length. Same patent as I2 (decision 11). |
| C1 | Cooke Ultra Speed Panchro f/1.5 (patent) | US 1,779,257 (Lee, filed 1928) | confirmed | S1 S2 | f = 1, F/1.5, 50° | 12 + stop, sph | clean, p.1 | new | Radii have only 2 decimals, so expect some EFL drift. Glass nD/V/Chance. Stop not stated. If the product is f/1.4, f/1.5 is 7% off (decision 9). |
| C5 | Leica Summilux-C 18mm T1.4 (patent) | US 8,508,864 B2 (Neil) Ex 1 | likely | S10 | ~18, f/1.4 | 33 + stop + 2 plate faces; aspheres S6, S32 | clean | new | The table puts the separation column before the radius. Ex 2 (40 mm) is in the DB. |
| C11 | Leica Summilux-C 100mm T1.4 (patent) | same, Ex 3 | likely | S10 | ~100, f/1.4 | 26 rows; aspheres S7, S22 | some codes garbled | new | S22 is both an asphere and the iris; check. Read glass codes from the PDF. |
| C24 | Leitz Prime 25mm T1.8 (patent) | US 11,143,848 B2 (Dodoc) Ex 1, Tables 6A/6B | likely (spec match only) | CF6 CF8 | 25, f/1.7 | 31 rows; 4 aspheres (C1-C9 + K) | image-only, clean type | new | Two floating groups and three focus positions; use the infinity position. Keep the 2.3 mm NBK7 cover plate. 15 elements. Decision 8. |
| C25 | Leitz Prime 35mm T1.8 (patent) | same, Ex 2, Tables 13A/B | likely (spec match only) | CF6 CF8 | 35 | 14 elements | as C24 | new | Ship only one of C25/C26 (decision 9). |
| C26 | Leitz Prime 35mm T1.8, variant B (patent) | same, Ex 3, Tables 20A/B | likely (spec match only) | CF6 CF8 | 35 | 14 elements | as C24 | new | Alternative to C25. |
| C27 | Leitz Prime 50mm T1.8 (patent) | same, Ex 4, Tables 27A/B | likely (spec match only) | CF6 CF8 | 50 | 14 elements | as C24 | new | As C24. |
| C13 | Panavision Primo 700mm f/2.75 (patent) | US 5,638,215 (Neil) | likely | CS1 | ~692.9, f/2.75 | 33 + iris + field stop; 2 liquid layers | one code garbled | new | A proof-of-concept design that may never have shipped. Derive the garbled liquid from nd/V. |
| C12 | Canon K35 24mm T1.5 | US 3,992,085 Ex 1 | likely | CS2 | | | | duplicate (FD 24/1.4 SSC Asph) | Alias or skip (decision 10). |
| C23 | Canon K35 50mm T1.3 MkIII | JP 1981-075613 Ex 1 | likely | CF1 | | | | duplicate (FD 50/1.2L) | Alias or skip (decision 10). |
| C9, C10, C22 | Cine-Xenon 25, Cinegon 10/6.5, Kinoptik Tegea | DB | | | | | | duplicate | Closed. |

### 2.4 Anamorphic

| ID | Product / display name | Source | Conf. | Tie | Stated | Surfaces | Legibility | DB | Notes |
|---|---|---|---|---|---|---|---|---|---|
| Z8 | ARRI/Zeiss Master Anamorphic 50mm T1.9 (patent) | US 8,858,099 B2 (Dodoc et al.) | confirmed | S4 AS1 | f'T 50 / f'W 25, 2x | 32 incl. stop S24; cylinders S8 Y, S9 X, S13 X, S28 Y, S29 X; even aspheres S1, S30 | OCR OK | new | Focus gaps for infinity and 490 mm; use infinity. BFL 31.686579. Glass is given by catalogue name (Ohara/Schott). Stop from T1.9 (user decision). P2.T7 calibration target. |
| A1 | Cooke Anamorphic/i 40mm T2.3 (patent) | US 9,341,827 B2 (Neil) | likely | S7 S8 S9 AS2 | fY 42.47 / fX 21.47, f/2.4, 2x | 28 + stop S22; X cyl S7, S8, S13; Y cyl S10, S11, S14, S15 | Certificate of Correction, pp.24-25 | new | Check the tolerance against the stated 42.47, not 40 (the stated value is 6% long). Squeeze runs 1.978-2.016 over focus. The patent gives a biconic image surface; use a flat image. P2.T7 calibration target. |
| A28 | Atlas Mercury 42mm T2.2 1.5x, Table 1 (patent) | US 12,379,576 B2 (Schultz, Dewald) Table 1 | likely (spec match only) | AL1 AL3 | none; traced fY 41.8 / fX 28.1 (1.49x) | 4 toroidal cylinders | clean | new | The listed gaps are for close focus. Use the infinity values THIC 2 8.3, THIC 4 26.2, THIC 6 4.8 and THIC 21 26.5. Drop the stray Nd numbers on the OBJ/IMA rows. Stop from T2.2. Decision 8. |
| A29 | Atlas Mercury 42mm T2.2 1.5x, Table 2 (patent) | same, Table 2 | likely (spec match only) | AL1 AL3 | traced 41.9 / 28.0 (1.50x) | cylinders inferred from FIG. 8 | clean | new | The listed gaps are already for infinity. Ship only one of A28/A29 (decision 9). |
| A32 | Servicevision Scorpiolens 2x (patent) | US 9,063,321 B2 (Vallés Navarro) | likely | AL5 AL6 | not stated | rear anamorphic; X cyl S13-14, S17-18; Y cyl S21, S26-27; asphere at S31 | clean | new | The asphere is printed at S30, but the curvature fits S31. Trace to find the focal length before naming it. Stop opening 28.289. |
| A16 | Sirui 50mm f/1.8 1.33x (patent) | US 10,838,171 B1 | likely | AS14 NBS15 | 50, f/1.8, 1.33x | cylinders | clean | new | Needs a BFL solve. Decision 12 (consumer anamorphics). |
| A17 | Sirui 35mm f/1.8 1.33x (patent) | US 10,831,002 B1 | likely | AS14 NBS15 | 35, f/1.8, 1.33x | cylinders | clean | new | Decision 12. |
| A18 | Sirui 24mm f/2.8 1.33x (patent) | EP 3 936 918 A1 / US 10,969,568 (A31) | likely | AS14 AL4 NBS15 | fY 24.4 / fX 18.3 | cylinders | EP indices to 2 decimals | new | Take the data from the US text (A31), which gives fY/fX. Use -327.020 there. Decision 12. |
| A19 | Sirui 75mm f/1.8 1.33x (patent) | EP 3 936 919 A1 / US 10,983,313 (A30) | likely | AS14 AL4 NBS15 | fY 75 / fX 56.4 | cylinders | clean | new | A30 is the US twin. Decision 12. |
| A23 | Iscorama-type 1.5x objective (patent) | US 3,517,984 | likely | AF5 AF2 | f = 1 V / 0.707 H, BFL 0.803 | 16, cylinders | clean, p.6 | new | No stop or F# is given; set one in the notes. Use r9 = +1.0800. |

Afocal attachments have no image of their own. They ship as composed reconstructions (section 3), or as attachment-only entries if the database accepts afocal entries.

| ID | Attachment | Source | Conf. | Tie | Stated | Surfaces | Legibility | Notes |
|---|---|---|---|---|---|---|---|---|
| A11 | Bausch & Lomb CinemaScope attachment (patent) | US 2,932,236 (Delano) | likely | S22 AS9 AF3 | afocal 2.01x | 9 | p.3 | The printed signs are inverted; flip all of them. |
| A12 | Chrétien Hypergonar (patent) | US 1,962,892 | likely | S22 AS10 | afocal 1.974x | 7 | clean | Signs as printed in the PDF (r1 -90, r13 -90). |
| A15 | Taylor Hobson 2x attachment (patent) | US 2,821,110 (G. H. Cook) Ex I | likely | AS13 | afocal 2x | 6 | pp.4-6 | Ex III is a 1.67x alternative. |
| A22 | Isco 1.414x attachment (patent) | US 3,511,557 Table I | likely | AS17 AF2 | afocal 1.414x | 6 | clean | Table II has a sign misprint at r5; use Table I. |

### 2.5 Seed-only designs (not shipped as products)

These are untied designs, or designs out of scope, that serve only as reconstruction seeds. The user has approved patent-only seeds.

| ID | Design | Source | Use as seed for | Notes |
|---|---|---|---|---|
| A2 | Scanoptic 2x afocal | US 2,944,464 (S20 AS3) | front attachments | 5 cylinders, ~10 surfaces. |
| A24 | Isco 2.09x crossed-cylinder | EP 0 388 704 Ex 3 (AF6) | front attachments | Infinity gaps E(3) 96.425 and E(9) 57.780. |
| A25 | ARRI/Jacobsen attachment | US 3,041,935 (AF7) | attachments | Cylinder axes not yet read. |
| A26 | Jacobsen rear anamorphic | US 2,997,920 (AF8) | rear designs | Element order and signs need a trace. |
| A27 | Bell & Howell (Cox) afocal ~2.09x | US 2,720,813 (AF9) | Kowa/B&H-style attachments | Misprint fix: t1 = .506. |
| A14 | Panavision zoom + rear anamorph ~1.30x | US 7,085,066 (AS12) | rear-anamorphic group only | Zoom; possible Primo ALZ11 lead. |
| A20 | Angénieux TV anamorphic zoom | FR 2 668 837 (AS15) | none until zooms are in scope | Zoom. |
| A21 | Canon anamorphic zoom ~1.9x | US 3,990,785 (AF4) | none until zooms are in scope | Zoom. |
| I3 | Kodak Petzval-type 100mm f/2.0 | US 2,500,046 (Schade) Fig. 2 | Petzval variants | 7 surfaces. NS-P1 replaces it as the shipped Petzval. |
| I4 | Biotar f/1.4 | US 1,786,916 Ex 2 | Helios-44 (NS-R2) | Same data as I17. |
| I14 | Tair f/4.5 | SU 78122 Ex 1/2 | Tair-11 (NS-R7) | All examples are f/4.5. |
| Z1 leads | Super Speed precursors | US 4,025,169, US 3,958,864 (S24 CS7) | NS-R6, NS-R17 | No tie. |
| C18 leads | Panchro/i Classic precursors | US 2,528,212, DE 1,076,394 B, DE 1,172,874 B (CF7) | NS-R19 | No tie. |
| C17 | Angénieux M1 25mm ~f/0.95 | US 2,701,982 (CS4) | ultra-fast seeds | 14 + stop. Ties on date and type only; it becomes a product only if decision 8 accepts that. |
| NS-P4-P8 | Laikin Petzval f/1.4, Tessar, Heliar, Cooke triplet, double Gauss | NSS4 | NS-R4, NS-R5 and others | Decision 5. |

## 3. Reconstruct

Methods:
- `composed`: an afocal cylinder attachment from section 2 mounted in front of a host prime.
- `optimised`: a seed design fitted to the published specs (P2.T6).

Feasibility: high = a diagram plus full specs; medium = specs and element counts; low = focal lengths and T-stops only (decision 3).

| ID | Proposed display name | Method | Seeds | Specs used | Diagram / sheet | Feas. | Notes |
|---|---|---|---|---|---|---|---|
| NA1-R1 | LOMO-style 35 BAS 4-13 50mm T2.5 2x (reconstruction) | composed | I17 or I1 base; A15 or A11 front | f' 50.1; 1:2 geometric, 1:2.5 effective; Σd 153.8; s' 32.1; A∞ 0.49 (2.04x, 1.93-2.15 over field); front 60x66, rear 20.7; frame 18.7x22; 2ω 51° | NA1S1 NA1S2 | high | Base is the OKS-1-50-1 Planar (s' 32.4). The BAS 22-2 variant is the same lens (NA1-R9). |
| NA1-R2 | LOMO-style BAS 10-1 35mm T3 2x (reconstruction) | composed | NS-R30 base; A15 front | f' 35; 1:2.5/1:3; Σd 119.4; s' 21.4; A∞ 0.48 (2.08x); 2ω 68°40′ | NA1S1 | high/medium | Base is the OKS-1-35-1 "Uran". |
| NA1-R3 | LOMO-style BAS 36-35-2 35mm f/1.4 2x (reconstruction) | composed | Gauss base; A15 | compensator + attachment; s' 36.9 | NA1S1 | medium | |
| NA1-R4 | LOMO-style BAS 13-1 300mm T4.7 2x (reconstruction) | composed | I20 base; A15 | f' 296.9; 1:4/4.7; Σd 194.7; s' 90.84; A∞ 0.5 | NA1S1 | medium | Telephoto base. |
| NA1-R5 | LOMO-style NAS 4-18 75mm T2.4 2x (reconstruction) | composed | Gauss base; A15 | Σd 153; s' 32.1; effective 1:2.6; square front | NA1S1 | medium | |
| NA1-R9 | LOMO-style BAS 22 / BAS 150 (reconstruction) | composed | as R1 | catalogue specs | NA1S1 | low/medium | Optional. |
| NA1-R19 | Technovision-style 20/25/32/50/85mm 2x (reconstruction) | composed | C14/I2 or NS-R6 base; A2 or A15 front | 2x front attachment on Speed Panchro and Super Speed | NA1S12 NA1S13 | medium | One focal length first, then the set. |
| NA1-R11 | Panavision-style C-series 2x (reconstruction) | composed | A11/A15 + Gauss + astigmatizer | focal lengths and T-stops | NA1S6 NA1S4 | low/medium | No diagram. |
| NA1-R23 | Kowa-style Prominar 40/50/75/100mm T2.3/2.3/2.8/3.4 (reconstruction) | composed | A27 front; Gauss base | image circle 31.1; T-stops per the Vantage sheet | NA1S16 NA1S17 S21 | low/medium | The real lens focuses internally; we model focus at the image plane. |
| NA1-R24 | Kowa-style 16-H / B&H-style attachment (reconstruction) | composed | A27 | ratio, size | NA1S18 | low/medium | |
| NA1-R26 | Möller-style 32/2x and 19/1.5x attachment (reconstruction) | composed | A15 / A22 | ratio, size | NA1S20 | low | Optional. |
| NA1-R27 | Optex-style 1.33x attachment (reconstruction) | composed | A22 scaled | ratio | NA1S21 | low | Optional. |
| NB11 | Master Anamorphic-style 28/35/40/60/75/100/135/180mm T1.9 (180 T2.8) (reconstruction) | optimised | Z8 | f, T, 2x, element counts | NBS1 NBS2 | medium | Check the method on Z8 first (P2.T7). |
| NB15 | Cooke Anamorphic/i-style S35 25/32/50/75/100/135mm T2.3, 180 T2.8, 300 T3.5, 65 macro (reconstruction) | optimised | A1 | f, T, 2x | NBS5 | medium | Check the method on A1 first (P2.T7). Macro: infinity only. |
| NB17 | Cooke Anamorphic/i FF-style 1.8x 32-180mm + 85 macro (reconstruction) | optimised | A1 | f, T, 1.8x | NBS5 | medium | |
| NB26 | Atlas Mercury-style 36/54/72/95mm T2.2, 138 T2.6 1.5x (reconstruction) | optimised | A28/A29 | f, T, 1.5x | AL3 | medium | Patent lens (A28/A29) covers the 42. |
| NB25 | Atlas Orion-style 2x 18-200mm T2 (reconstruction) | optimised | A28 architecture | f, T, 2x | AL2 AL3 | high/medium | US 12,535,663 has no table; FIG. 7 shows the Orion 80. |
| NB19 | Hawk-style V-Lite 2x (reconstruction) | optimised | Z8 or A32 | f, T, 2x | NBS6 | medium | |
| NB20 | Hawk-style V-Lite 1.3x (reconstruction) | optimised | A16-A19 | f, T, 1.3x | NBS6 | medium | |
| NB21 | Hawk-style V-Plus (reconstruction) | optimised | Z8 | f, T | NBS6 | medium | |
| NB23 | Hawk65-style 1.3x (reconstruction) | optimised | A16-A19 | f, T, 1.3x | NBS6 | medium | Has an oval iris (decision 2). |
| NB30 | Laowa-style Proteus 2x (reconstruction) | optimised | Z8 / A32 | f, T, element counts | NBS10 | medium | |
| NB31 | Nanomorph-style 1.5x (reconstruction) | optimised | A28 | f, T | NBS10 | medium | |
| NB33 | Blazar-style Remus 1.5x (reconstruction) | optimised | A28 | f, T | NBS11 | medium | |
| NB34 | Great Joy-style 1.8x (reconstruction) | optimised | A1 | f, T | NBS10 | medium | |
| NB37 | Sirui-style Venus 1.6x (reconstruction) | optimised | A16-A19 | f, T | NBS15 | medium | |
| NB38 | Sirui-style Saturn 1.6x (reconstruction) | optimised | A16-A19 | f, T | NBS15 | medium | |
| NB13, NB29, NB32, NB35, NB36, NA1-R10, R12, R13, R14, R17 | ALFA, Horizon, Nanomorph LF, Vazen, Pavo, Elite, Panavision E/G/T, Ultra Panatar | optimised | as above | f, T only | various | low | Defer unless decision 3 accepts specs-only rebuilds. |
| NA1-R15 | Panavision-style Auto Panatar (reconstruction) | composed | A11 | f, T | NA1S7 | medium | The cylinders rotate with focus, which is a moving group. Infinity only, or follow-up. |
| NS-R2 | Helios-44-style 58mm f/2 (reconstruction) | optimised | I17 | f, F#, 6/4, dimensions | Yakovlev V1 pp.99-102 | high | |
| NS-R3 | Jupiter-9-style 85mm f/2 (reconstruction) | optimised | I15 | f, F#, 7/3 | Yakovlev p.103 | high | |
| NS-R4 | Trioplan-style 100mm f/2.8 (reconstruction) | optimised | I9 / NS-P7 | f, F#, 3/3 | S17 | high | Not needed if I9 ships. |
| NS-R5 | Cooke Speed Panchro-style Series I-III set (reconstruction) | optimised | C14 / C1 | f, T per focal length | S1 S2 | high | |
| NS-R6 | Zeiss Super Speed-style Mk I 25/35/50/85mm T1.3 (reconstruction) | optimised | DB Planar/Distagon | f, T, cross-sections | NSS7 S24 | high (50/85), medium (25/35) | |
| NS-R7 | Tair-11-style 133mm f/2.8 (reconstruction) | optimised | I14 / I20 | f, F#, dims | Yakovlev p.124 | medium | Ships with 20 blades. |
| NS-R8 | Helios-40-style 85mm f/1.5 (reconstruction) | optimised | I17 | f, F#, 6/4 | Yakovlev | medium-high | |
| NS-R9 | Kino-Plasmat-style 100mm f/2 (reconstruction) | optimised | I17 | f, F# | S17 | medium | Replaces I12, whose DRP text could not be read (user decision). |
| NS-R10 | Primoplan-style 58mm f/1.9 (reconstruction) | optimised | DB 5/4 (Zuiko 85mm F2) | f, F# | S28 | medium | Replaces I19, whose DRP text could not be read (user decision). |
| NS-R11 | LOMO RO3-3M-style 50mm f/2 (reconstruction) | optimised | I17 | f, F#, GOI glass | NS-P10 | medium-high | |
| NS-R13 | Mir-1-style 37mm f/2.8 (reconstruction) | optimised | DB retrofocus | f, F#, GOI glass | NS-P10 NS-P11 | medium-high | |
| NS-R31 | LOMO OKS Gauss/Biotar-style 28-100mm (reconstruction) | optimised | I17 | catalogue specs | NS-P10 NS-P11 | medium-high | Covers NS-R12 (OKS umbrella). |
| NS-R32 | LOMO Tair-style 150/200/300mm (reconstruction) | optimised | I20 | catalogue specs | NS-P11 | medium | |
| NS-R34 | Mir-2 / Mir-7-style (reconstruction) | optimised | DB retrofocus | catalogue specs | NS-P11 | medium | |
| NS-R14 | Cooke S4/i-style (reconstruction) | optimised | C5 / DB | f, T, element counts | NSS6 S26 | medium | |
| NS-R15 | Zeiss Ultra Prime-style (reconstruction) | optimised | Z4 / DB | f, T, counts | NSS8 S5 | medium | |
| NS-R16 | Canon K35-style (reconstruction) | optimised | C12/C23 DB entries | f, T | S11 | medium | |
| NS-R17 | Zeiss Super Speed-style Mk II/III (reconstruction) | optimised | NS-R6 | f, T | S24 | medium | |
| NS-R19 | Cooke Panchro/i Classic-style (reconstruction) | optimised | NS-R5 | f, T | CF7 | medium | |
| NS-R18 | Zeiss Standard Speed-style (reconstruction) | optimised | DB Planar | f, T | S25 | medium-low | |
| NS-R29, R30, R33 | LOMO 16 mm primes, retrofocus wides, 70 mm primes | optimised | DB / I17 | catalogue specs | NS-P11 | medium/low | Optional. |
| NS-R20, R21, R23-R28, R35 | Kinoptik Apochromat, Baltar/Super Baltar, S5/i, S7/i, Supreme, Signature, Primo, Ultra/Super Speed, Yakovlev V2 extras | optimised | various | f, T only | various | low | Defer (decisions 3 and 7). |

Shipped reconstructions, by row:
- NA1-R1: 50mm. NA1-R2: 35mm. NA1-R5: 75mm.
- NA1-R19: 50mm. NA1-R11: C40, C50, C75, C100. NA1-R23: 40, 50, 75, 100mm.
- NB26: 72, 138mm. NB25: 40, 50, 65, 80mm. NB33: 45, 65, 100mm. NB37: 50, 75, 100mm. NB15: 32, 50, 100mm. NB17: 40, 50mm. NB30: 45, 60mm. NB31: 35mm.
- NS-R2, NS-R3, NS-R8, NS-R11, NS-R13, NS-R34 (Mir-2 29mm): as listed. NS-R9: 100mm. NS-R5: 32, 40, 75mm. NS-R6: 25, 35, 50, 85mm. NS-R31: 28, 75, 100mm.
- NS-R14: 25, 32, 50, 75mm. NS-R15: 24, 32, 50, 85mm. NS-R19: 32, 50, 75mm. NS-R18: 24, 32, 50, 85mm. NS-R16: 35, 55, 85mm.
- Every other row in this section: not shipped.

Dropped reconstructions. Each was optimised and its best result still misses the limits in `tools/optics/reconstruct/README.md`. Spots are RMS, at a fraction of the frame's half width (x) or half height (y).

| Row | Lens | Reason |
|---|---|---|
| NA1-R3 | LOMO-style BAS 36-35-2 35mm f/1.4 | Spot 0.118 mm at 0.7 x; the limit is 0.06. |
| NA1-R4 | LOMO-style BAS 13-1 300mm T4.7 | Astigmatism 1.84 mm; the limit is 0.25. |
| NA1-R19 | Technovision-style 32mm 2x | The image ends 2.8 mm short of the image circle's edge along x. |
| NB11 | Master Anamorphic-style 35mm T1.9 | Spot 0.189 mm at 0.7 y; the limit is 0.06. |
| NB11 | Master Anamorphic-style 60mm T1.9 | Spot 0.068 mm at 0.7 x; the limit is 0.06. |
| NB11 | Master Anamorphic-style 75mm T1.9 | Spot 0.119 mm at the x edge; the limit is 0.075. |
| NB11 | Master Anamorphic-style 100mm T1.9 | Spot 0.410 mm at the x edge; the limit is 0.075. |
| NB15 | Cooke Anamorphic/i-style 75mm T2.3 | Spot 0.132 mm at the y edge; the limit is 0.075. |
| NB17 | Cooke Anamorphic/i FF-style 75mm T2.3 | Spot 0.193 mm at the y edge; the limit is 0.075. |
| NB17 | Cooke Anamorphic/i FF-style 100mm T2.3 | Astigmatism 4.24 mm; the limit is 0.25. |
| NB26 | Atlas Mercury-style 36mm T2.2 | Spot 0.171 mm at 0.7 x; the limit is 0.06. |
| NB26 | Atlas Mercury-style 95mm T2.2 | Spot 0.065 mm at 0.7 x; the limit is 0.06. |
| NB30 | Laowa-style Proteus 35mm T2 | Spot 0.154 mm at 0.7 x; the limit is 0.06. |
| NB31 | Nanomorph-style 50mm T2.4 | Spot 0.106 mm at the x edge; the limit is 0.075. |
| NB31 | Nanomorph-style 65mm T2.4 | Spot 0.223 mm at the x edge; the limit is 0.075. |
| NB34 | Great Joy-style 50mm T2.9 | Spot 0.093 mm at 0.7 x; the limit is 0.06. |
| NB37 | Sirui-style Venus 35mm T2.9 | The image ends 2.4 mm short of the image circle's edge. |
| NB38 | Sirui-style Saturn 35mm T2.9 | The image ends 2.8 mm short of the image circle's edge along x. |
| NS-R7 | Tair-11-style 133mm f/2.8 | Spot 0.271 mm at the x edge; the limit is 0.06. |
| NS-R10 | Primoplan-style 58mm f/1.9 | Spot 0.095 mm at the x edge; the limit is 0.08. |
| NS-R16 | Canon K35-style 18mm T1.5 | Astigmatism 5.15 mm; the limit is 0.25. |
| NS-R17 | Zeiss Super Speed-style Mk II 18mm T1.3 | Focal length 17.66 mm instead of 18, and spot 0.079 mm at the y edge; the limit is 0.06. |
| NS-R19 | Cooke Panchro/i Classic-style 25mm T2.2 | Spot 0.222 mm at 0.7 y; the limit is 0.06. |
| NS-R32 | LOMO Tair-style 150mm f/2.8 | Spot 0.151 mm at the x edge; the limit is 0.06. |
| NS-R32 | LOMO Tair-style 200mm f/2.8 | Spot 0.157 mm at the x edge; the limit is 0.06. |
| NS-R32 | LOMO Tair-style 300mm f/3.5 | Spot 0.103 mm at the x edge; the limit is 0.06. |

## 4. Excluded

| Product | Reason |
|---|---|
| Zeiss Super Speed, Standard Speed, Ultra Prime (Z1-Z3) | No patent tie; reconstructed instead (section 3). |
| Zeiss Supreme Prime (Z5) | Only design patents exist. |
| Zeiss Supreme Prime Radiance (Z6) | US 11,202,020 covers a coating, not a prescription. |
| CZ.2 28-80 T2.9 (Z16) | Zoom (US 9,128,272 B2 emb. 2; confirmed tie). Decision 1. |
| Cooke S4/i, S5/i, S7/i (C2-C4) | No patent tie (S26); reconstructed instead. |
| Summicron-C (C6) | The DB entry is the CL still lens (DE 2222892); not a cine lens. |
| Canon K35 18/35/55/85 (C7) | No patent tie. |
| Panavision Primo, Ultra Speed (C8) | No patent tie. |
| Opic, GB 157,040 (C15) | Table unreadable. |
| Varo, GB 398,307 (C16) | Abstract only. |
| Angénieux M1 (C17) | Ties on date and type only; kept as a seed (decision 8). |
| Panchro/i Classic, Super Baltar, Signature (C18-C20) | No patent tie. |
| Kowa, Canon CN-E, Sigma, Tokina cine primes (C21) | No patent tie. |
| Tair-11 as a patent lens (I14) | All patent examples are f/4.5; reconstructed instead. |
| Dallmeyer Petzval, US 65,729 (I3 lead) | Not transcribable. |
| Cooke Anamorphic/i 35-140 (A13) | Zoom. Decision 1. |
| A3, A4 (Panavision T-series) | No table / no prescription. |
| Panavision C, E, G, Primo anamorphics (A5, A6) | Filings have no tables (Wallin US 2,890,622 etc.); reconstructed instead. |
| Kowa anamorphic (A7) | No patent found; reconstructed instead. |
| Hawk, DE 10 2012 104 099 (A8) | No table. |
| LOMO anamorphic (A9) | No patent; LOMO sheets are first-order only. |
| Atlas Orion, US 12,535,663 (A10) | No table; reconstructed instead (NB25). |
| MiniHawk, WO 2017/012843 (A33) | Covers the aperture only. Decision 2. |
| APO Panatar, Super Panatar (NA1-R16) | Squeeze comes from prisms, which need tilted or decentred surfaces. Decision 4. |
| Foton-A on a zoom, OPF-19-1A, OPF-29-1A (NA1-R6 to R8) | The zoom has no prescription; zoom scope. |
| Primo AL / ALZ11 (NA1-R18) | Zoom; A14 lead only. |
| Hawk V-series zooms, Optimo A2S zooms (NB22, NB27); Foton zoom (NS-R22) | Zoom. |
| Todd-AO (NA1-R22) | Spherical, low data. |
| Angénieux Ultra Compact (NB28) | Not anamorphic. |
| Chen freeform design (NB2); NB3, NB4 | Freeform / no licence; cite only. |
| Smartphone 1.33x design (habr) | Not a cine lens. |
| Cylindrical singlet (NB1) | Test fixture, not a product. |
| Duplicates: NA1-R20 = A11, NA1-R21 = A12, NA1-R25 = A22/A23, NB10 = Z8, NB14 = A1, NB18 = A13, NB39 = A16-A19, NB40 = A32, A30/A31 = A19/A18 | Merged into the patent rows. |

## 5. Open decisions for the user

1. **Zoom lenses.** Z16, A13, A14, A20, A21, NA1-R6 to R8, NA1-R18, NB22, NB27, NS-R22. Default: exclude them from M478; keep A14/A20/A21 as seeds; reopen once multi-configuration support exists.
2. **Oval-iris hybrids.** NB23 (Hawk65), A33/NB24 (MiniHawk). Default: ship NB23 with a round stop and an `iris: oval` metadata note; drop MiniHawk, which has only an oval iris to model.
3. **Reconstructions with no diagram** (specs and element counts only). Low-feasibility rows in section 3. Default: allow them only where the element count is known; defer the f/T-only rows.
4. **Prism-squeeze lenses.** NA1-R16 APO Panatar, Super Panatar. Default: drop them; adding tilted/decentred surfaces is its own milestone.
5. **Laikin designs via the MIT-licensed repository** (NS-P4 to P8). They originally come from a copyrighted textbook. Default: use them only as seeds, never as shipped lenses.
6. **Soviet catalogue scans** (NS-P10, NS-P11) as reconstruction inputs. The data covers glass, dimensions and diagrams, but no radii. Default: yes, citing the catalogue page in `basis:`.
7. **Modern cine primes with specs only.** NS-R14, R15, R23 to R28. Default: ship the medium-feasibility rows (R14, R15) and defer the low ones.
8. **Ties that rest on a spec match only.** A28/A29 (Atlas Mercury), C24 to C27 (Leitz Prime), C17 (Angénieux M1). Default: ship A28 and C24 to C27 as `likely`, with "spec match" in the notes; keep C17 as a seed.
9. **Example choices.** Defaults:
   - I3: drop it; NS-P1 replaces it.
   - I9: Ex III.
   - I15: ship it as a Sonnar patent lens and also seed NS-R3.
   - I20: Ex 3.
   - Z16: excluded with the zooms.
   - C1: ship at the stated f/1.5.
   - I16: ship at the stated f/4, with f/4.5 in the notes.
   - C25 rather than C26.
   - A28 rather than A29.
10. **DB duplicates under cine names.** C12 (K35 24), C23 (K35 50). Default: add an alias entry (a cine display name pointing to the existing prescription) rather than a second copy.
11. **Speed Panchro at two focal lengths.** C14 (25 mm native) and I2 (scaled to 50 mm). Default: ship both, since they cover two different formats.
12. **Consumer anamorphics.** A16 to A19, NB37, NB38 (Sirui). Default: include them; these are the only clean 1.33x data available.
13. **Coating and flare variants.** NB12 (ARRI flare sets), NB16 (Cooke SF). Default: metadata variants of the base entry, not new prescriptions.
14. **Stop size where the patent states none.** Z4, Z9, Z10, Z8, A28, A29, A23, I9, I15, I20, C1. Default: size the stop from the product T-stop (or catalogue f-number) and record `stop: from T-stop` in the notes.

## 6. Proposed batches

| Task | Rows | Count | Split? |
|---|---|---|---|
| P2.T1 vintage | I2, I5, I7, I9, I12, I15, I16, I17, I19, I20, NS-P1; I18 blades metadata | 11 + 1 metadata | No. I12 and I19 wait on manual DRP PDFs; move them last. |
| P2.T2 Zeiss | Z4, Z9, Z10, Z11, Z12, Z13, Z14, Z15 | 8 | No. |
| P2.T3 Cooke and other spherical | C1, C14, C5, C11, C24, C25, C27, C13; C12 and C23 aliases | 8 + 2 aliases | No. |
| P2.T4 anamorphic transcriptions | Z8, A1, A28, A32, A23, A16, A17, A18, A19; afocal A11, A12, A15, A22 | 9 + 4 attachments | Yes: T4a Z8, A1, A28, A32, A23 (cine); T4b Sirui A16-A19 + the four attachments. |
| P2.T8 composed front anamorphics | NA1-R1, R2, R3, R4, R5, R19, R11, R23, R24 (R9, R26, R27 optional) | 9 (+3) | No. R23 and R19 are sets; count one focal length per row first. |
| P2.T9 optimised anamorphics | NB11, NB15, NB17, NB26, NB25, NB19, NB20, NB21, NB23, NB30, NB31, NB33, NB34, NB37, NB38 | 15 rows (many are sets) | Yes: T9a calibrated families NB11, NB15, NB17, NB26, NB25; T9b Hawk, Laowa, Nanomorph, Blazar, Great Joy, Sirui. |
| P2.T10 spherical reconstructions | NS-R2, R3, R4, R5, R6, R7, R8, R10, R11, R13, R31, R32, R34, R14, R15, R16, R17, R18, R19 (R9 fallback) | 19 | Yes: T10a vintage/Soviet R2, R3, R4, R7, R8, R10, R11, R13, R31, R32, R34; T10b cine R5, R6, R14, R15, R16, R17, R18, R19. |

The von Rohr Petzval (NS-P1) is a transcription, so it sits in P2.T1, not P2.T10.

## 7. Totals

| Section | Rows |
|---|---|
| Transcribe, vintage | 11 new + 1 metadata + 6 closed |
| Transcribe, Zeiss | 8 new + 1 closed |
| Transcribe, Cooke and other | 8 new (one of C25/C26) + 2 alias + 3 closed |
| Transcribe, anamorphic | 9 new lenses (one of A28/A29) + 4 attachments |
| Seed-only | 15 |
| Reconstruct | 50 table rows (3 of them group 22 deferred or optional items), anamorphics first |
| Excluded | 32 rows |
| Open decisions | 14 |

## Sources

**Old keys, carried over**

| Key | Source |
|---|---|
| S1 | https://cookeoptics.com/news-and-events/the-history-of-panchro-part-1/ |
| S2 | https://cookeoptics.com/?p=24636, https://cookeoptics.com/cooke-history/, https://www.fdtimes.com/wp-content/uploads/2013/01/Cooke-Book-2013-FDTimes.pdf |
| S3 | https://en.wikipedia.org/wiki/Horace_William_Lee |
| S4 | https://www.zeiss.com/photonics-and-optics/us/cinematography/service/patents.html |
| S5 | https://arri.com/en/cine-lenses/arri-zeiss-fujinon-lenses/legacy/ultra-prime-lenses/arri-ultra-prime-lenses-technical-data |
| S6 | https://www.zeiss.com/photonics-and-optics/us/cinematography/lenses/master-prime-lenses.html |
| S7 | https://patents.google.com/patent/US9341827 |
| S8 | https://patents.google.com/patent/US20140300973 |
| S9 | https://uspto.report/patent/app/20160170186, https://www.9235.net/patent/US10078201B2.html |
| S10 | https://www.9235.net/patent/US8508864B2.html, https://www.fdtimes.com/pdfs/articles/leica/Leica_Report_10-10HighRezPrint.pdf |
| S11 | https://mail.cinelenswiki.com/lens:canonk-35mki35mmt1.4 |
| S12 | https://www.panavision.com/about/history-awards, https://en.wikipedia.org/wiki/Panavision, https://www.panavision.com/products/g-series-anamorphic-prime-lenses |
| S14 | https://en.wikipedia.org/wiki/Helios-44, https://casualphotophile.com/2019/02/13/carl-zeiss-jena-biotar-58mm-f-2-lens-review/ |
| S15 | https://lens-db.com/canon-50mm-f12-lsm-1956, https://camerapedia.fandom.com/wiki/Canon_39mm_screw_lenses |
| S16 | https://lensvisualizer.pages.dev/articles/heliar-history, https://www.largeformatphotography.info/forum/archive/index.php/t-134385.html |
| S17 | https://en.wikipedia.org/wiki/Plasmat_lens, https://www.meyer-optik-goerlitz.com/en/history/ |
| S18 | https://en.wikipedia.org/wiki/Tair_(lens) |
| S19 | https://en.wikipedia.org/wiki/Petzval_lens |
| S20 | https://patents.google.com/patent/US2944464, https://patents.google.com/patent/US2702493, https://patents.google.com/patent/US20170192210A1/en, https://patents.google.com/patent/EP1733280A4/en |
| S21 | https://www.sharegrid.com/lens-sets/kowa-cine-prominar-anamorphic, https://www.cinelenswiki.com/mfg:kowa |
| S22 | https://en.wikipedia.org/wiki/CinemaScope, https://widescreenmuseum.com/widescreen/wingcs1.htm |
| S23 | https://patents.google.com/patent/US3915558A/en, https://uspto.report/patent/grant/3,874,771 |
| S24 | https://www.keslowcamera.com/gear/zeiss-super-speed-primes/, https://cinelenswiki.com/_export/xhtml/lens:zeisssuperspeedplanar50mmt1.3mkii |
| S25 | https://www.keslowcamera.com/gear/zeiss-standard-speed-primes/ |
| S26 | https://cookeoptics.com/cooke-optics-ip, https://cined.com/cooke-s4-and-s4-i-lenses-discontinued-end-of-an-era |
| S28 | https://www.meyer-optik-goerlitz.com/en/lens-archive/primoplan-58-f1.9-archive |
| S29 | https://kamerastore.com/products/kmz-85mm-f2-jupiter-9-contax-kiev |
| S30 | https://en.wikipedia.org/wiki/Cooke_Optics, https://www.hyperphysics.gsu.edu/hbase/geoopt/mulens.html |
| S31 | https://kamerastore.com/products/kodak-178mm-f2-5-7-aero-ektar-5x5-1 |
| DB | `Gui/Resources/Optics/lenses.zmx.gz`, built from OpticsDatabase commit 1b007269eda014b9e4d23670d5d5d7dd2dfe6de5 |

**Vintage**

| Key | Source |
|---|---|
| SI1 | https://cookeoptics.com/cooke-history/ |
| SI2 | https://zeissikonveb.de/start/objektive/normalobjektive/biotar.html |
| SI3 | https://zeissikonveb.de/start/objektive/normalobjektive/sonnar.html |
| SI4 | https://www.photrio.com/forum/threads/biotar-lens-id.148572/ |
| SI5 | https://www.johndesq.nl/graflex/aeromemorandum.htm |
| SI6 | https://rangefinderforum.com/threads/canon-rangefinder-lens-designers.47261/ |
| SI7 | https://camera-wiki.org/wiki/Canon_39mm_screw_lenses |
| SI8 | https://www.flickr.com/photos/paulemans/51267769067 |
| SI9 | https://mysku.club/blog/diy/85709.html |
| SI10 | https://vestnikprib.bmstu.ru/articles/1351/1351.pdf |
| SI11 | https://www.largeformatphotography.info/forum/archive/index.php/t-134385.html |
| SI12 | https://www.zeissikonveb.de/start/objektive/normalobjektive/primoplan.html |
| IF1 | USPTO image server, https://image-ppubs.uspto.gov/dirsearch-public/print/downloadPdf/<number> |
| IF2 | https://new.fips.ru/registers-doc-view/fips_servlet?DB=RUPAT&DocNumber=78122&TypeFile=html |
| IF3 | https://en.wikipedia.org/wiki/Cooke_triplet |
| IF4 | https://en.wikipedia.org/wiki/Zeiss_Sonnar |

**Spherical cine**

| Key | Source |
|---|---|
| CS1 | https://www.laserfocusworld.com/optics/article/16553182/design-and-applications |
| CS2 | https://mail.cinelenswiki.com/lens:canonk-35mki24mmt1.6 |
| CS3 | https://www.zeiss.com/photonics-and-optics/en/cinematography/lenses/ultra-prime-lenses.html |
| CS4 | https://en.wikipedia.org/wiki/Angenieux |
| CS5 | https://cinelenswiki.com/mfg:bausch_lomb |
| CS6 | https://www.arri.com/en/company/press/press-releases-2020/the-full-range-of-arri-signature-prime-lenses-are-now-available-and-shipping |
| CS7 | https://patents.justia.com/inventor/erhard-glatzel |
| CS8 | https://www.bhphotovideo.com/c/product/674785-reg/zeiss__digiprime_complete_cine_lens.html |
| CF1 | https://cinelenswiki.com/lens:canonk-35mkiii50mmt1.3 |
| CF2 | cinelenswiki Canon K-35 pages, https://www.cinelenswiki.com/ |
| CF4 | https://www.panavision.com/about/history-awards |
| CF5 | USPTO 7,006,141 (IF1) |
| CF6 | USPTO 11,143,848 (IF1) |
| CF7 | https://cinelenswiki.com/lens:cke75csp2 |
| CF8 | https://www.keslowcamera.com/gear/leitz-primes/, https://www.leitz-cine.com/leitz-prime |
| CF10 | USPTO 7,880,978 (IF1) |

CF3 is the same source as S4, and CF9 the same as S26.

**Anamorphic patents**

| Key | Source |
|---|---|
| AS1 | https://patents.google.com/patent/US8858099B2 |
| AS2 | https://cookeoptics.com/anamorphic-i/ |
| AS3 | https://patents.google.com/patent/US2944464 |
| AS4 | https://patents.google.com/patent/US2702493 |
| AS5 | https://patents.google.com/patent/US20170192210A1 |
| AS6 | https://patents.google.com/patent/US2890622, https://patents.google.com/patent/US3428398 |
| AS7 | https://patents.google.com/patent/DE102012104099A1 |
| AS8 | https://patents.google.com/patent/US12379576B2, https://patents.google.com/patent/US12535663B2, https://patents.google.com/patent/US20260147195A1 |
| AS9 | https://patents.google.com/patent/US2932236 |
| AS10 | https://patents.google.com/patent/US1962892 |
| AS11 | https://patents.google.com/patent/US20160103302A1 |
| AS12 | https://patents.google.com/patent/US7085066B2 |
| AS13 | https://patents.google.com/patent/US2821110 |
| AS14 | https://patents.google.com/patent/US10838171B1, https://patents.google.com/patent/US10831002B1, https://patents.google.com/patent/EP3936918A1, https://patents.google.com/patent/EP3936919A1 |
| AS15 | https://patents.google.com/patent/FR2668837A1 |
| AS16 | https://patents.google.com/patent/US3990785 |
| AS17 | https://patents.google.com/patent/US3517984, https://patents.google.com/patent/US3511557, https://patents.google.com/patent/EP0388704A2 |
| AF2 | https://en.wikipedia.org/wiki/Iscorama |
| AF3 | https://collection.sciencemuseumgroup.org.uk/objects/co18431/anamorphic-lens-for-cinemascope-camera |
| AF4 | https://patents.google.com/patent/US3990785A |
| AF5 | https://patents.google.com/patent/US3517984A |
| AF6 | https://patents.google.com/patent/EP0388704A2 |
| AF7 | USPTO 3,041,935 (IF1) |
| AF8 | USPTO 2,997,920 (IF1) |
| AF9 | USPTO 2,720,813 (IF1) |
| AL1 | USPTO 12,379,576 (IF1) |
| AL2 | USPTO 12,535,663 (IF1) |
| AL3 | https://atlaslensco.com/pages/mercury-series-anamorphic-lenses |
| AL4 | USPTO 10,983,313 and 10,969,568 (IF1) |
| AL5 | https://www.fdtimes.com/tag/servicevision/, https://www.fdtimes.com/?p=10424 |
| AL6 | https://www.tvbeurope.com/?p=20496 |
| AL7 | https://patents.google.com/patent/WO2017012843A1, USPTO 10,942,420 |

AF1 is the same source as AS7.

**Anamorphic non-patent, set 1**

| Key | Source |
|---|---|
| NA1S1 | https://sites.google.com/site/olexservicelenses/home/anamorphic-prime-lenses (and subpages), https://sites.google.com/site/olexservicelenses/home/anamorphic-zoom-lenses |
| NA1S2 | https://cinelenswiki.com/lens:lomo35mmt2.835nas10-1 |
| NA1S3 | https://www.filmanddigitaltimes.com/wp-content/uploads/2013/08/Anamorphic-Math-FDTimes.pdf |
| NA1S4 | http://www.fdtimes.com/pdfs/articles/anamorphic/FDTimes-Anamorphic-Special-May2015.pdf |
| NA1S5 | ShareGrid and Keslow Camera Elite anamorphic pages |
| NA1S6 | https://www.panavision.com/about/history-awards |
| NA1S7 | https://panavision.com/camera-and-optics/optics/product-detail/ap-auto-panatar |
| NA1S8 | in70mm.com invention page; American Cinematographer, September 2003 |
| NA1S9 | https://widescreenmuseum.com/widescreen/wingup2.htm |
| NA1S10 | https://www.panavision.com/camera-and-optics/optics/product-detail/ultra-panavision-70 |
| NA1S11 | https://www.panavision.com/products/ultra-panatar |
| NA1S12 | https://www.scheimpflug.com/post/a-history-of-technovision |
| NA1S13 | cinelenswiki Technovision pages, https://www.cinelenswiki.com/ |
| NA1S14 | https://artsandculture.google.com/story/FQVBhBIIlKg2IA |
| NA1S15 | in70mm.com Todd-AO pages; https://widescreenmuseum.com/ |
| NA1S16 | https://www.pstechnik.de/info/documents/8740_kowa_anamorphic/ps-sc-kowa.pdf |
| NA1S17 | https://www.vantagefilm.com/file/edee/downloads/rentals/vintage-kowa-anamorphics.pdf |
| NA1S18 | Kamerastore Kowa 16-D listing |
| NA1S19 | https://en.wikipedia.org/wiki/Iscorama |
| NA1S20 | https://ian-partridge.com/moller_scope.html |
| NA1S21 | https://www.vintagelensesforvideo.com/optex-century-anamorphic-lens-review/ |

**Anamorphic non-patent, set 2.** These keys were renamed from S* to NBS* to avoid clashing with the old keys.

| Key | Source |
|---|---|
| NBS1 | arri.com, ARRI Master Anamorphic leaflet |
| NBS2 | NA1S4 (FDTimes anamorphic special, 2015) |
| NBS3 | https://www.arri.com/en/camera-systems/cine-lenses/master-anamorphic-flare-sets |
| NBS4 | https://www.arrirental.com/en/lenses/alfa |
| NBS5 | cookeoptics.com Anamorphic/i S35 and FF spec sheets |
| NBS6 | vantagefilm.com Hawk spec sheets |
| NBS7 | atlaslensco.com |
| NBS8 | angenieux.com |
| NBS9 | zeiss.com, ZEISS Horizon |
| NBS10 | venuslens.net, laowacine.com |
| NBS11 | blazarlens.com |
| NBS12 | vazen.cn |
| NBS13 | dzofilm.com |
| NBS15 | https://store.sirui.com/pages/lens-spec-table |

**Spherical non-patent and catalogues**

| Key | Source |
|---|---|
| NSS1 | von Rohr, 1899, https://archive.org/details/theorieundgesch00rohrgoog |
| NSS4 | Laikin designs as data, https://github.com/HarrisonKramer/optiland (MIT) |
| NSS5 | https://github.com/mjhoptics/ray-optics |
| NSS6 | https://cookeoptics.com/wp-content/uploads/2021/11/Cooke-Lens-Specs-Brochure.pdf |
| NSS7 | https://www.pacificrimcamera.com/rl/01386/01386.pdf, https://www.fdtimes.com/pdfs/articles/zeiss/ZEISS_Book-150m_2up.pdf |
| NSS8 | https://www.nacinc.jp/wp-content/uploads/2014/12/ultraprime_catalog.pdf |
| NS-P10, NS-P11 | GOI 1963 and Yakovlev 1970/71 catalogue scans, https://www.lallement.com/pictures/files.htm |

**Cited only, not used as data:** Laikin, *Lens Design*; Smith, *Modern Lens Design*; Kingslake, *A History of the Photographic Lens*; Slyusarev; Begunov; SMPTE papers (Newcomer, Rosin, Cook); Lippman 2021; Zhang 2019.
