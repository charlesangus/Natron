# Output Recipes

An output recipe says what file a finished picture becomes and which paper it is proofed on: the
size, the file profile, the proof profile, the file type and a few colour choices. Open the
recipes from Edit > Output Recipes... The list on the left groups them into Shipped, Mine and
Shared, and the right side edits the one selected. The less common fields are under Advanced.

## Shipped recipes

| Recipe | File |
| --- | --- |
| Web | sRGB JPEG, long edge 2048 pixels, quality 90 |
| Lab Print (sRGB) | sRGB JPEG, quality 95, 8x12 in at 300 ppi |
| Lab Print (Adobe RGB) | as Lab Print (sRGB), in an Adobe RGB (1998) compatible space |
| Fine Art Printer (Paper Profile) | 16-bit TIFF converted to the paper's profile |
| Full Size Master | 16-bit TIFF in the picture's own colour space, every pixel |

Shipped recipes are read-only. Change one and press Save Copy, and the change goes into a copy,
"Lab Print (sRGB) copy", in Mine. The shipped recipe stays as it was. Duplicate does the same
without a change.

## File profile and proof profile

These two profiles do different jobs.

- **File Profile** is the colour space the file is written in and the profile embedded in it. Most
  labs want sRGB, and some take Adobe RGB. Ask the lab and use what it asks for. The picture is
  converted to this profile with File Intent and File Black Point Compensation.
- **Proof Profile** is your paper's profile, from the lab or from the paper maker. It drives the
  on-screen proof, which shows how the print will look on that paper. The file is not converted to
  it: the lab converts the file itself, with the intent it chooses. Proof Intent only sets how the
  proof shows the print.

Simulate Paper White shows the paper's own white in the proof and always brings the ink's black
with it. Black point compensation does nothing in perceptual, so its box is off there.

When you drive the printer yourself there is no lab to convert the file. The Fine Art Printer
recipe converts the file to the paper's profile instead: its File Profile is "Same as Proof
Profile". Allow Proof Profile As File Profile, under Advanced, lets any recipe do this.

Each profile menu offers the built-in profiles, the profiles you have imported and Choose File...
Below the menu are the profile's description, its paper white and its kind. A profile that cannot
do the job is greyed out, and its tooltip says why. A file profile must be an RGB profile, while a
proof profile may be RGB or CMYK.

## Size

- **Print Size** fits the picture inside Print Width x Print Height at PPI, in either orientation.
  A 3:2 picture on a 12x18 in print at 300 ppi becomes 5400x3600 pixels whether it is landscape or
  portrait. A picture of another shape leaves a border on one side. Print Unit is inches or
  centimetres, and PPI is always pixels per inch.
- **Long Edge in Pixels** scales the picture so its long edge has that many pixels.
- **Full Size** keeps every pixel.

## When something is missing

- With a missing or unusable proof profile, the recipe still exports and the proof is off. The
  window says so.
- With a missing file profile, the recipe cannot export, and the window names the profile it
  needs. It never falls back to sRGB.
- A recipe remembers each profile by its bytes as well as its file name. Suppose a profile file is
  replaced under the same name, for instance when the lab updates it. The recipe keeps using the
  old bytes while they are still there and offers Use New Profile to switch.
- A recipe file that cannot be read, or that was written by a newer version, is listed under
  Unreadable with the reason. It is never changed or deleted.

## Sharing

Export... writes one recipe to a single JSON file. When the recipe uses imported profiles, you can
include them in that file. A profile belongs to the lab or the paper maker who made it, so share it
only where they allow it. Import... adds a recipe file, saves the profiles it carries and keeps
the recipe's ID. If a recipe with that ID is already there, the import gets a new ID.

A team can also share a folder. List shared folders, in search order, in Preferences > Color
Management > Recipe Folders. A shared folder is laid out like your own folder. Natron only reads a
shared folder it cannot write to. When two folders hold a recipe with the same ID, the one in your
own folder is used and the other is listed as shadowed. A user recipe never replaces a shipped
one.

## Where the files are

Your own recipes are in `~/.config/INRIA/Natron/OutputRecipes/`, one JSON file per recipe named
after its ID. Imported profiles are in its `Profiles/` folder under their own file names. When you
import a different profile under a name that is already used, the old file is kept as
`<name>-<first 8 characters of its hash>.icc`, so recipes that use it keep working.

Saving writes a temporary file and renames it over the recipe. A crash during the save leaves the
old recipe whole. Natron reads the folders each time the window opens and does not watch them, so
reopen the window to see files someone else added.
