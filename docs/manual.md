# OTARU user manual

OTARU is a photo app for Windows and the Mac that develops RAW photos through simulated film and paper.
This manual is for a photographer who has used Lightroom a little.

Your original photo files are never changed. Edits are stored separately, in the catalog.

This manual names the Windows keys. On a Mac, press Command for Ctrl and Option for Alt. The menus are in the bar at the top of the screen.

## Contents

1. [Install and first start](#1-install-and-first-start)
2. [The screen](#2-the-screen)
3. [Bringing photos in](#3-bringing-photos-in)
4. [Choosing photos](#4-choosing-photos)
5. [First development](#5-first-development)
6. [The controls in the right panel](#6-the-controls-in-the-right-panel)
7. [Crop, straighten, Upright, lens corrections](#7-crop-straighten-upright-lens-corrections)
8. [Masks](#8-masks)
9. [Borders, date stamp, light leaks, grain, mist](#9-borders-date-stamp-light-leaks-grain-mist)
10. [Copying settings, presets, virtual copies, undo](#10-copying-settings-presets-virtual-copies-undo)
11. [Export](#11-export)
12. [Moving from Lightroom](#12-moving-from-lightroom)
13. [AI connection](#13-ai-connection)
14. [Colour on the monitor](#14-colour-on-the-monitor)
15. [When something goes wrong](#15-when-something-goes-wrong)
16. [All keys](#16-all-keys)

## 1. Install and first start

### What you need

- Windows: 64-bit Windows 10 (1809 or later) or Windows 11, and a graphics card with Vulkan 1.3 and a recent graphics driver
- Mac: Apple silicon (M1 or later) and macOS 26 or later

So far OTARU has been tested only on Windows 11 with a GeForce RTX 3080 Ti (12 GB), and on a MacBook Pro with M3 Pro (36 GB) and macOS 26.7.

### Install on Windows

1. Download `OTARU-…-setup.exe` from Releases at https://github.com/frwks-studio/otaru.
2. Run the installer.
3. The installer is not signed, so Windows may show a warning. Click "More info", then "Run anyway".
4. Follow the steps. The installer speaks English and Korean.

The Start menu gets OTARU and "OTARU Catalog Converter". A desktop icon is made only if you choose it.

### Install on a Mac

1. Download `OTARU-…-arm64.dmg` from Releases at https://github.com/frwks-studio/otaru and open it.
2. Drag OTARU onto Applications. Drag OTARU Catalog Converter too if you want to convert a Lightroom catalog.
3. Open OTARU from Applications. It has no Apple Developer signature, so macOS stops it the first time. Press "Done".
4. Open System Settings › Privacy & Security, scroll down and press "Open Anyway" beside the message about OTARU. This is needed once for each app.

To update, quit OTARU and drag the new one onto Applications. macOS may ask again.

### First start

- The window opens maximised.
- A catalog is made at `Documents\OTARU\OTARU_Catalog.otaru`.
- Later starts reopen the last catalog and the last photo.
- To change the language, use Settings › Language (English, 한국어). It starts in English.
- To change the look, use Settings › Theme (Dark Gray, Light Gray).

### The catalog

A catalog is a folder that holds the photo list, edits, ratings and collections. Its name ends in `.otaru`.

- Use File › New Catalog…, Open Catalog… and Open Recent Catalog.
- Every edit is saved as you make it. Ctrl+S finishes saving now and shows the time.
- File › Save Catalog As… copies the catalog and switches to the copy.
- The top line of the File menu shows where the current catalog is.

## 2. The screen

| Place | What is there |
|---|---|
| Top bar | Panel buttons, Library and Develop switch, colour values, action buttons |
| Left panel | Navigator, Presets, History, Collections |
| Middle | The photo (Loupe), Grid or Compare |
| Right panel | Develop: scope and controls / Library: Info, Keywords, Metadata |
| Bottom | Filmstrip |

### Top bar

- The buttons at the far left and far right open and close the left and right panels.
- The Library | Develop switch changes the screen.
- The centre shows the R G B values (0–255) of the photo under the cursor.
  - They are sRGB values, taken before the monitor correction.
  - The place is empty when the cursor is off the photo, or while you paint a mask.
- Buttons on the right: Without Film, Show Negative, Crop, Masking, Undo, Redo, Export.
- The ⋯ button: Copy Settings…, Paste Settings, Save as Preset…, Reset Settings.

### Hiding panels

| Key | What it does |
|---|---|
| F7 | Left panel |
| F8 | Right panel |
| F6 | Filmstrip |
| Tab | Both side panels |
| Shift+Tab | All panels |

Drag the edge of the right panel to change its width.

### Viewing

- Fit shows the whole photo. Fill covers the whole view; what does not fit is cut off, and you can drag the photo to see it.
- The Navigator has Fit, 100% and 300%. The arrow beside them opens a menu with Fit, Fill and 6% to 1600%; so does View › Zoom. The buttons show your last choices: Fit or Fill, and the last zoom besides 100%.
- In Fit or Fill, click the photo to zoom to the last zoom you chose. Click again to go back.
- Drag a zoomed photo to move it. The next photo opens at the same zoom and place.
- Right-click outside the photo to choose the Background Color (Black, White, Dark Gray, Medium Gray, Light Gray).
- The View menu has Info Overlay, Composition Overlay, Aspect Overlay, Clipping and Before/After Split.

#### Compare

Puts a fixed reference beside the photo you are working on. Press C, or the Compare icon at the lower left.

- Left, Reference: drag a photo there from the filmstrip. It stays while you choose other photos, until you drop another one.
- Right: the photo you have open. Choose another one in the filmstrip, or press Left or Right.
- An image file dropped on the left side from outside OTARU (from Windows Explorer, for example) is imported into the catalog and becomes the reference.
- Double-click the right photo to see it alone. The reference is kept until you close OTARU.

#### Image Wipe

Compares two photos on top of each other.

1. Click the first photo (A), then Ctrl+click the second (B) in the filmstrip or the grid.
2. Press Ctrl+W, or one of the four icons at the lower left: Horizontal, Vertical, Diagonal, Mix. The same four are in View › Wipe Style.
3. Drag anywhere on the photo. A is before the line, B behind it. Mix fades one into the other; drag left and right.

- You can drag on outside the viewer. Past the edge the line comes in again from the other side with A and B changed over. At the edge of the monitor the mouse stops: let go and drag again.
- A click zooms as usual. To move a zoomed photo, drag in the Navigator.
- Adjusting A shows at once. B is developed again when its own edits change.
- Film borders are not shown during a wipe. It pauses in Crop, Masking and the Guided tool, and ends when the selection is no longer two photos. Nothing of it is saved or exported.

To compare a film with no film, one photo is enough: turn on Without Film in the top bar, then press Ctrl+W or one of the four icons. A is the photo with its film, B the same photo without it. Your adjustments show on both; B follows when you let go of the slider. Turn off Without Film to end it.

## 3. Bringing photos in

There are two ways. Open photos where they are, or import them as copies.

### Open a folder or photos

- Ctrl+O: open a folder
- Ctrl+Shift+O: open photos (you can pick several)
- Drop a folder or photos onto the window
- File › Recent Folders

Photos you open are added to the catalog. The files stay where they are.

### Import

1. Open File › Import… (Ctrl+Shift+I).
2. Click "Choose Photos…" or "Choose Folder…". You can Include Subfolders.
3. Choose "Copy to a folder" or "Add in place (no copy)".
4. To copy, set the destination with "Choose…".
5. Choose how to Organize: "Into Selected Folder" (the default) or "By Date".
6. Click "Import".

Good to know:

- Each copy is read back and compared with the original byte for byte.
- Originals are only read.
- Photos already in the catalog or the destination are not copied again.
- A different file with the same name is copied with `-2`, `-3`. Nothing is overwritten.
- An import cannot be undone. To take photos out, use Remove from Catalog.
- The "Previous Import" collection shows what you just imported.

### Supported files

- RAW: arw srf sr2 nef nrw cr2 cr3 crw rw2 raw dng rwl 3fr fff raf orf pef srw mos iiq erf kdc dcr mrw
- Picture files: jpg jpeg tif tiff png heic heif

HEIC can be opened but not exported. On Windows, opening HEIC may need the HEIC codec of Windows.

### Network folders

Opening, import, catalogs, relinking and export work with network folders such as `\\server\folder`.
The catalog converter and the AI connection need a drive letter.

## 4. Choosing photos

### Views

| Key | View |
|---|---|
| G | Grid |
| E | Loupe (one photo) |
| C | Compare (with a reference) |
| D | Develop |

Above the grid are the Cell size slider and two buttons.

- Square grid (the default): square cells.
- Masonry grid: photos stacked in their own shape. Marks show when you point at a photo.

Select several photos with Ctrl+click, Shift+click, a drag from empty space, or Ctrl+A. Ctrl+D clears the selection.

### Ratings, flags, colour labels

| Key | What it does |
|---|---|
| 1–5 | Stars |
| 0 | No Rating |
| P | Picked |
| X | Rejected |
| U | Unflagged |
| 6–9 | Colour label Red, Yellow, Green, Blue |

For the Purple label use Photo › Set Color Label.
In Library you can also click the stars, flags and labels in the Info panel.

### Filter and sort

- Library › Filter narrows by Rating, Flag, Color Label, Edited or Unedited.
- For ratings choose At Least (≥), At Most or Exactly.
- Ctrl+L turns filtering on and off.
- Each folder or collection remembers its own filter. "Lock Filter" keeps one filter everywhere.
- Library › Sort: File Name or Capture Time, Ascending or Descending.

### Find

Press Ctrl+F and type words in the "Search" box above the grid.

### Collections

- Use the + button of Collections to make a collection or a smart collection.
- Drag photos from the grid onto a collection, or use Library › Add to Collection.
- Deleting a collection leaves the photos in the catalog.
- A smart collection gathers photos that match rules. Choose "all" or "any", then add rules.
- Rules can use file name, keywords, capture date, camera, lens, rating, film and more.
- "All Photos" and "Missing Photos" are listed here too.

### Keywords and metadata

Write these in the right panel of Library.

- Ctrl+K: go to the keyword box.
- Separate keywords with commas.
- Click in the Keyword List to add or remove a keyword on the selected photos.
- Metadata: title, caption, creator, copyright, place.
- With several photos selected they change together. Differing values show as "Mixed".
- A virtual copy shares these values with its original.

### Remove from Catalog

- In Library press Delete, or right-click › Remove from Catalog….
- The photo files are not deleted. Their edits are kept.
- After "Don't show again", turn the question back on in Settings › Ask Before Removing from Catalog.
- Press Ctrl+Z in Grid to bring them back.
- Removing an original also removes its virtual copies.
- Ctrl+Backspace removes all Rejected photos from the catalog.

## 5. First development

1. Pick a photo and press D.
2. In Film & paper, choose a film. You can also click a film card.
3. The film's recommended paper is chosen with it. You may pick another paper.
4. Set the brightness in Exposure.
5. Set the colour in White balance.

At first the film is "No Film": until you choose one, the photo is shown as it is.

When a photo opens you first see the camera's own preview picture, then the picture OTARU developed replaces it.

### Films and papers

- There are 79 films and 16 papers.
- Film cards are grouped as Negative, Slide, Cine and B&W.
- Paper cards are grouped as Paper and Print Film.

### No Film

"No Film", the first item in the film list, develops without film and paper.
The controls that belong to film and print are then greyed out, as are grain, mist, halation, light leak, date stamp and Scene Curve.
Noise Reduction and the basic edits still work.

To compare for a moment while a film is chosen, hold the `\` key. The top bar also has "Without Film". While it is on, Image Wipe puts the two over each other.

### Exposure

- Exposure: -5 to +5 EV. Default 0.
- Film exposure (advanced): -20 to +20 EV.
- Camera Filter: None, Hoya X0, X1, Y2, YA3, R1.

### Auto Exposure

It is off at first. Turn it on in Settings › Auto Exposure.

- On photos that use a film, OTARU meters the photo and puts the value on the Exposure slider.
- "Auto" shows under the Exposure row.
- If you move the Exposure slider yourself, auto turns off for that photo only.
- Resetting the Exposure row turns auto on again.
- If you have edited photos, OTARU asks before it turns the switch on or off.

### White balance

- Temperature: 2000 to 12000 K. It starts As shot.
- Tint: -100 to +100.
- Buttons: As shot, Daylight, Tungsten.
- Press W for the eyedropper, then click something that should be grey.
- For picture files such as JPEG, temperature and tint are relative, -100 to +100.

### Carry settings to the next photo

With Settings › Carry Settings to Next Photo on, a photo opened for the first time takes the settings of the one before.
It is off at first. Ctrl+Z goes back to the photo's own defaults.

### Using sliders

- Click on the track to jump there.
- Hold Shift while dragging to move finely.
- Click the value box to type. Dragging sideways on the box also changes the value.
- Double-click to go back to the default.
- Click a slider's name, then press + or - to move one step.

The ↺ in a section header resets that section. Sections with an On switch can be turned off as a whole.
The Reset button at the bottom of the panel resets the whole photo.

### Scope

At the top right of Develop are Hist, Wave and Vector. Press J to mark clipped highlights and shadows.

## 6. The controls in the right panel

In the order of the panel sections.

### Crop & Rotate, Lens Corrections, Transform

See chapter 7.

### Exposure, White balance

See chapter 5.

### Calibration

Shadows Tint, and the hue and saturation of red, green and blue. All run from -100 to +100.

### Scene Curve

A curve that changes brightness before the light reaches the film. The histogram of the scene stands behind it. Click anywhere in the plot to put a point there: the curve bends to it.

### Light Leak, Date Stamp

See chapter 9.

### Film & paper

| Control | Meaning |
|---|---|
| Film, Paper | Choose from the list or the cards |
| Film Development, Print Development | Development time (only for stocks that have it) |
| Paper Grade | 00 to 5. Default 2 |
| Scan film only | Scan the film without printing. Off at first |
| Invert | With Scan film only, turns a negative into a positive |
| DIR Couplers | On switch and amount (0 to 2, default 1). "DIR advanced" holds the details |

### Print

| Control | Range | Default |
|---|---|---|
| Print exposure | 0.02 to 2 | 1 |
| Y filter | -200 to 200 | 0 |
| M filter | -200 to 200 | 0 |

### Grain, Mist, Halation & other

See chapter 9. Noise Reduction is inside the Grain section.

| Noise Reduction | Default |
|---|---|
| Luminance | 0 |
| Detail | 50 |
| Contrast | 0 |
| Color | 0 |
| Detail (of Color) | 50 |
| Smoothness | 50 |

All run from 0 to 100.

### Basic

| Control | Range |
|---|---|
| Brightness, Contrast | -50 to 50 |
| Highlights, Shadows | -100 to 100 |
| Whites, Blacks | -50 to 50 |
| Texture, Clarity, Dehaze | -100 to 100 |
| Vibrance, Saturation | -100 to 100 |

### Tone Curve

A Point curve and a Parametric curve, for Luma, Red, Green or Blue.
The Parametric curve has Highlights, Lights, Darks and Shadows.

### Color Mixer

- Hue, Saturation and Luminance for eight colours (Red, Orange, Yellow, Green, Aqua, Blue, Purple, Magenta).
- Point Color: click "Add Point", then click a colour in the photo. Up to eight points.
- There is a B&W switch.

### Color Grading

Colour wheels for Shadows, Midtones, Highlights and Global. Blending and Balance set how they mix.

### Detail

Sharpening.

| Control | Range | Default |
|---|---|---|
| Amount | 0 to 150 | 0 |
| Radius | 0.5 to 3.0 | 1.0 |
| Detail | 0 to 100 | 25 |
| Masking | 0 to 100 | 0 |

### Border

See chapter 9.

## 7. Crop, straighten, Upright, lens corrections

### Crop

Press R.

- Drag a corner or an edge of the box to resize it.
- Aspect: Original, As Shot, 1 × 1, 4 × 5, 5 × 7, 2 × 3, 16 × 9, Custom.
- A: lock the ratio. X: swap orientation.
- Hold Shift while dragging to keep the photo's own ratio.
- Enter: done. Esc: cancel.
- Ctrl+Alt+R: reset the crop.

### Angle and flip

- Angle slider: -45 to 45 degrees.
- Dragging outside the crop box also rotates. A grid shows while you rotate.
- Ctrl+[ and Ctrl+] rotate 90 degrees left and right.
- Flip Horizontal and Flip Vertical are in the Photo menu.

### Transform and Upright

Upright buttons: Off, Auto, Guided, Level, Vertical, Full.

- Choosing anything but Off resets the crop and the Transform sliders. Rotation and flips stay.
- Hold Alt while choosing to keep them.
- Guided: draw two to four guides along lines that should be straight.
- Shift+T turns the Guided tool on and off. Enter or Esc ends it. Delete removes the selected guide.

| Transform slider | Range |
|---|---|
| Vertical, Horizontal | -100 to 100 |
| Rotate | -10 to 10 |
| Aspect | -100 to 100 |
| Scale | 50 to 150 |
| X Offset, Y Offset | -100 to 100 |

"Constrain Crop" is off at first.

### Lens Corrections

- Enable Profile Corrections: on at first. It applies when the file carries lens data.
- Remove Chromatic Aberration: on at first.
- Distortion, Vignetting: strength of the profile correction (0 to 200, default 100).
- "No profile in this file" means there is no automatic correction.
- Manual: set distortion, purple fringe, green fringe, vignetting and midpoint yourself.

## 8. Masks

Change only part of a photo.

### Start

- The Masking button in the top bar, or Shift+W.
- K: Brush. M: Linear Gradient. Shift+M: Radial Gradient.

While masking, the right panel shows only the mask list and the chosen mask's adjustments. Press Enter or Esc to finish.

### Making masks

- "New" makes a mask. Up to eight.
- A mask can have several parts (up to 16). Combine them with "Add", "Subtract" and "Intersect".
- Each part can be inverted.
- Right-click a mask for Rename…, Duplicate and Delete.

### Brush

| Setting | Range | Default |
|---|---|---|
| Size | 0.2 to 50% | 5% |
| Feather | 0 to 100 | 50 |
| Flow | 0 to 100 | 100 |
| Density | 0 to 100 | 100 |

- [ and ]: size. Shift+[ and Shift+]: feather.
- Mouse wheel: size.
- /: switch between brush A and brush B.
- Hold Alt to erase.
- Hold Space and drag to move the photo.
- O: show the overlay. It turns on by itself when you paint.

### Gradients

- Drag on the photo to make one, then adjust it with its handles.
- Hold Shift while dragging a linear gradient to snap to 15 degrees.
- Feather of a radial gradient: 0 to 100 (default 50).

### Mask adjustments

- Amount: 0 to 100%. The strength of the mask.
- Exposure: -4 to +4 EV. It changes the light before it reaches the film.
- Basic (without Dehaze), Tone Curve, Color Mixer (without Point Color), Color Grading.
- Detail: Moiré 0 to 100, to reduce coloured patterns.

Masks follow the picture through crop, rotate and Transform.
In Copy Settings, masks are unchecked at first. Presets do not include them.

## 9. Borders, date stamp, light leaks, grain, mist

### Border

| Style | Meaning |
|---|---|
| None | No border |
| Black, White | Plain border |
| 35 mm | Film strip with sprocket holes and edge printing |
| Film edge | Black film edge with a white paper margin |
| 120 film | Medium-format film strip |
| Slide mount | A slide frame |

- Width: 1 to 15% (default 5%). Not used for 35 mm, 120 film or Slide mount.
- With Film edge it is called "Paper width".
- The border goes around the photo and does not cover it. The exported size includes it.
- On screen the border shows in Fit view.

### Date Stamp

Prints the capture date the way a compact film camera did. Off at first.

| Setting | Choices |
|---|---|
| Camera | Contax T2 (default), Konica BiGmini F, Nikon AF600 QD, Fujifilm NATURA CLASSICA |
| Format | 'YY MM DD, DD MM 'YY, YYYY MM DD |
| Corner | On Camera (default): the camera held the right way up. Flip Camera: held upside down |
| Size | 0.5 to 3 (default 1) |
| Brightness | -2 to 8 EV (default 2.5) |

A real camera prints the date in one place of the film, so there are only these two:

| Photo | On Camera | Flip Camera |
|---|---|---|
| Landscape | Lower right, upright | Upper left, upside down |
| Portrait | Upper right, reads upwards | Lower left, reads downwards |

The date keeps its brightness when you change the photo's exposure; use Brightness to change it.

A photo with no capture time gets no stamp.

### Light Leak

Light that leaked onto the film. Off at first.

- Kind: Random, Roll End, Bands, Wash, Sprocket Holes, Film Edge, Streaks, Film Window, From the Front.
- Amount: 0 to 4 (default 1). Size: 0.3 to 3 (default 1).
- "New Leak" makes a different shape.
- The leak gets brighter with the photo's exposure.

### Grain

On at first.

| Setting | Range | Default |
|---|---|---|
| Amount | 0.25 to 4 | 1 |
| Uniformity | -0.5 to 0.05 | 0 |
| Blur | 0 to 2 px | 0.89 |

### Mist

The effect of a diffusion filter on the lens. Off at first.

- Type: Black Pro-Mist, Pro-Mist, Glimmerglass, CineBloom.
- Strength: 0 to 2 (default 0.5). Size: 0 to 4 (default 1). Halo warmth: -1.5 to 1.5 (default 0).

Mist uses a lot of graphics memory.

### Halation & other

On at first.

- Amount: 0 to 4 (default 1). Size: 0 to 4 (default 1).
- Format: 8, 16, 35, 60 or 120 mm (default 35). It changes the size of grain and glow.

## 10. Copying settings, presets, virtual copies, undo

### Copy and paste settings

1. On the source photo press Ctrl+C.
2. Check what to copy and click "Copy".
3. Select the target photos and press Ctrl+V.

- At first the film, print and after-print items are checked. Check exposure, white balance, crop, lens corrections, transform and masks yourself if you want them.
- Ctrl+Shift+C copies without the window.
- The grain pattern and the light leak pattern are not copied.
- A paste onto several photos is undone with one Ctrl+Z in Grid.

### Presets

- Make one with the + of Presets, or Photo › Save as Preset….
- Click to apply. Rest the mouse on it to preview.
- Right-click: Update with Current Settings, Rename…, Set Rating, Note…, Delete.
- Drag to change the order.
- Presets do not include crop or masks.

### Virtual copies

A second development of the same file. No new file is made.

- Ctrl+' or Photo › Create Virtual Copy.
- To remove it, Photo › Remove Virtual Copy….

### Undo and History

- Ctrl+Z: undo. Ctrl+Y or Ctrl+Shift+Z: redo.
- Click an earlier step in History on the left to go back.
- History is saved in the catalog and is still there after a restart.
- In Develop, Ctrl+Z undoes edits to the open photo.
- In the Library grid, Ctrl+Z undoes actions on several photos (paste, remove, keywords and so on).
- Import and relinking cannot be undone.

## 11. Export

### One photo

1. Open the photo.
2. Press Ctrl+E.
3. Check the settings and click Export.

### Many photos

Select photos in the grid or filmstrip and press Ctrl+E.

- A progress window appears. "Run in Background" lets you keep editing.
- To start that way, turn on "Export in background" (off at first).
- While you edit, the export waits.
- The progress window closes when done. It stays if a photo failed.
- If "Stopping…" takes long, press "Run in Background" to go on working.

### Location and names

- "Default path" (on at first) makes `Export_JPG` (`Export_TIFF` for TIFF, `Export_PNG` for PNG) in the folder above the photo's folder.
- Set another folder with "Choose…".
- If the file exists: Ask what to do, Use a new name (-2, the default), Overwrite, Skip. With many photos, the question also has "Cancel Export".
- Your original photos are never overwritten.
- Naming rule: Original name, Text - Sequence, Date - Original name, Custom.

### File settings

| Setting | Choices |
|---|---|
| Format | JPEG (default), TIFF, PNG |
| Bit depth | TIFF and PNG can be 16-bit. Default 8 |
| Quality (JPEG) | 100, 95 (default), 90, 85, 80 |
| Color space | sRGB (default), Display P3, Adobe RGB, ProPhoto RGB, Rec.709 (Gamma 2.4) |

ProPhoto RGB is offered only for 16-bit TIFF or PNG.

### Size

- Original Size, Width × Height, Long Edge, Short Edge, Dimensions (long × short), Megapixels, Percentage, Instagram.
- Resolution: 300 ppi at first.
- "Keep grain size" is on at first.

### Instagram

"Instagram" places the photo on a ground of fixed size.

- Post 3:4 (1080 × 1440, default), Post 4:5 (1080 × 1350), Story, Reel 9:16 (1080 × 1920), or Custom (320 to 4096 px).
- Set the Background (white at first) and the Margin (0 to 20%, default 3%).

### Export presets

Save settings you use often with "Add…". Three come built in:

- JPEG sRGB, original size
- JPEG sRGB, 2048 px long edge, quality 80
- TIFF 16-bit Adobe RGB, 300 ppi

### Watermark

- Choose a PNG file and check "On".
- Set Position (bottom right at first), offsets, size and Opacity. You can also drag it on the preview.
- The watermark is not stored in export presets.

### Metadata

- Include: All (default), Copyright only, None.
- "Leave out location (GPS)" and "Leave out camera and lens serial numbers" are on at first. So location and serial numbers are not written unless you change this.
- PNG files get no location or serial numbers.

### Other

- "Open the folder in Explorer after exporting" is off at first.
- File › Export LUT… turns the colour of the film, paper and exposure into a LUT file. Grain, white balance, curves and edits are left out.

## 12. Moving from Lightroom

Use "OTARU Catalog Converter" in the Start menu.

1. Choose "Lightroom Classic Catalog…" or "Folder with XMP Files…".
2. Keep Lightroom closed.
3. Click "Convert".
4. When it finishes, open the new catalog in OTARU with File › Open Catalog….

- Your old catalog and photos are only read.
- Develop settings, snapshots and faces are not converted.
- Crop, rotation and orientation are not carried over either.
- Missing photos are added too, and marked until the files are back.
- Network folders need a drive letter.
- The result is written to `conversion-report.txt`.

It has not yet been tried on a real Lightroom catalog. Please check the result.

## 13. AI connection

You can connect OTARU to an AI program that supports MCP.
It can find photos, look at small previews, and export to one folder that you name.

- To let the AI change the film and sliders of the open photo, turn on Settings › Allow AI Control. It is off at first, and shows the warning before it goes on.
- Its changes show in History as "AI change", and Ctrl+Z undoes them.
- **Warning: what the AI looks at goes to its maker's servers (for Claude, Anthropic):** small pictures, file names, titles, keywords and the like. Using it is your choice.
- Choose which catalogs the AI can see in Settings › Catalogs AI Can See: "Choose for each catalog" gives it only those you tick, "All catalogs" also those you open later. Nothing is ticked at first, so the AI sees no photo until you choose. A change applies at once.

How to register it and what to watch for is in [otaru-mcp.md](otaru-mcp.md) (Korean).

## 14. Colour on the monitor

On a Mac there is nothing to set: OTARU marks its picture as sRGB, and macOS converts it with the monitor's profile.

On Windows, OTARU converts colours to your monitor's own ICC profile itself. Recommended settings:

1. In Windows Settings › Display › Color profile, turn off "Automatically manage color for apps".
2. In the same place, choose the right ICC profile for your monitor.
3. Turn HDR off.

If automatic colour management or HDR is on, OTARU turns its monitor correction off and tells you.
When you move the window to another monitor, that monitor's profile is used.

## 15. When something goes wrong

### Missing photos

If you move or rename a file, its cell shows a "!" mark.

- Open Library › Find Missing Photos…, choose where to search and click "Relink".
- Or right-click the photo and choose "Locate…".
- The "Missing Photos" collection lists them.
- Photos are matched by name, capture time, camera and size.
- Point to renamed photos one by one with "Locate…".
- Relinking changes only the catalog. It cannot be undone.

### Drive not connected

You see "Drive … is not connected". Connect the drive or network and open again.

### Not enough graphics memory

You see "Not enough GPU memory for this render".

- Close programs that use the graphics card, such as DaVinci Resolve.
- Turn off Mist.
- Try again.

### The first picture is slow

Reading a RAW file and developing it on film takes time. Meanwhile you see the camera's preview or a saved picture.
Set the size of the saved previews in Settings › Saved previews limit, 1 to 20 GiB (default 10).

### The file changed

If an export says "The file changed", open that photo once, then export it again.

### Where things are kept

| What | Where |
|---|---|
| Catalog (default) | `Documents\OTARU\OTARU_Catalog.otaru` |
| Saved previews | `previews` inside the catalog folder |
| Settings, presets, export presets | `%LOCALAPPDATA%\OTARU` |
| LUTs (default) | `Pictures\OTARU` |

On a Mac the settings folder is `~/Library/Application Support/OTARU`; the others have the same names in your home folder.

For a backup, keep the catalog folder, the settings folder and your original photos together.

### Uninstalling

Uninstalling or updating OTARU does not delete your catalog, presets or settings.
The folders in the table above stay. On a Mac, drag OTARU from Applications to the Trash.

## 16. All keys

While you type in a text box, the box's own keys come first.

### File and edit

| Key | What it does |
|---|---|
| Ctrl+O | Open a folder |
| Ctrl+Shift+O | Open photos |
| Ctrl+Shift+I | Import |
| Ctrl+E | Export |
| Ctrl+S | Save the catalog |
| Alt+F4 | Exit |
| Ctrl+Z | Undo |
| Ctrl+Y, Ctrl+Shift+Z | Redo |
| Ctrl+C | Copy Settings… |
| Ctrl+Shift+C | Copy settings without the window |
| Ctrl+V, Ctrl+Shift+V | Paste Settings |
| Ctrl+A / Ctrl+D | Select All / Select None |

### View

| Key | What it does |
|---|---|
| G / E / C / D | Grid / Loupe / Compare / Develop |
| Ctrl+0 / Ctrl+1 | Fit / 100% |
| Left, Right | Previous, next photo |
| Up, Down | Row above, row below in the grid |
| F6 / F7 / F8 | Filmstrip / left / right panel |
| Tab / Shift+Tab | Both side panels / all panels |
| I | Info overlay |
| J | Clipping |
| Y | Before/After Split |
| Ctrl+W | Image Wipe (two photos selected, or Without Film on) |
| Hold `\` | Without Film |
| N | Show Negative |
| O / Shift+O | Next overlay / rotate overlay |

### Library

| Key | What it does |
|---|---|
| 0–5 | Stars |
| 6–9 | Colour label Red, Yellow, Green, Blue |
| P / X / U | Picked / Rejected / Unflagged |
| Ctrl+F | Find |
| Ctrl+L | Filtering on or off |
| Ctrl+K | Keywords |
| Ctrl+' | Create Virtual Copy |
| Delete | Remove from Catalog (in Library) |
| Ctrl+Backspace | Remove Rejected photos (in Library) |

### Develop tools

| Key | What it does |
|---|---|
| R | Crop |
| Ctrl+[ / Ctrl+] | Rotate left / right 90 degrees |
| Ctrl+Alt+R | Reset Crop |
| W | White Balance Selector |
| Shift+T | Guided tool |
| Shift+W | Masking |
| K / M / Shift+M | Brush / Linear / Radial |

### While cropping

| Key | What it does |
|---|---|
| A | Lock the ratio |
| X | Swap orientation |
| Shift+drag | Keep the photo's own ratio |
| Enter / Esc | Done / cancel |

### While masking

| Key | What it does |
|---|---|
| Enter, Esc | Done |
| Delete | Delete the selection |
| O | Overlay |
| [ / ] | Brush size |
| Shift+[ / Shift+] | Feather |
| Mouse wheel | Brush size |
| / | Switch brush A and B |
| Hold Alt | Erase |
| Hold Space and drag | Move the photo |
