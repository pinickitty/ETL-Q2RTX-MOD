# RTX keywords for mappers

You can tell the ray-traced renderer what your surfaces are made of: metal, glass, glossy tile, how strong a
lamp is, your own normal map. You write this in your shader files, with lines that start with `q3map_rtx_`.

**Players without RTX see your map exactly as before.** Stock ET: Legacy, ET 2.60b and q3map2 all skip any
shader line that starts with `q3map_`. They read to the end of the line and carry on. So these lines change
nothing for them and nothing in your compile.

Without keywords, the renderer guesses each surface from its texture and shader. Keywords replace the guesses
with your own choices.

## 1. The one rule

Every keyword line:

- starts with `q3map_rtx_`,
- sits on a line of its own,
- goes **outside** the `{ }` stages, at the top of the shader, next to `surfaceparm` and `q3map_surfacelight`.

If you break this rule, stock ET rejects the whole shader and draws the surface with its "missing shader"
picture (orange and black squares in ET: Legacy) for every player without RTX. The game rejects a shader when it
meets a keyword it does not know, unless the keyword starts with `q3map_` and sits outside the stages.

Wrong (stock ET shows the missing-shader picture here):

```
textures/pinn_erd/steel_plate
{
    rtx_material metal              // no q3map_ prefix: the game rejects the shader
    {
        map $lightmap
        q3map_rtx_roughness 0.3     // inside a stage: the game rejects the shader
    }
}
```

Right:

```
textures/pinn_erd/steel_plate
{
    q3map_rtx_material metal
    q3map_rtx_roughness 0.3
    {
        map $lightmap
        rgbGen identity
    }
    {
        map textures/pinn_erd/steel_plate.tga
        blendFunc GL_DST_COLOR GL_ZERO
    }
}
```

The renderer warns about both mistakes in its console, with the file and line number.

## 2. Quick start

A metal plate with your own normal map, a warm lamp and a window:

```
textures/pinn_erd/steel_plate
{
    implicitMap -
    q3map_rtx_material metal
    q3map_rtx_roughness 0.35
    q3map_rtx_normalmap textures/pinn_erd/steel_plate_n.tga
}

textures/pinn_erd/lamp_wall01
{
    qer_editorimage textures/pinn_erd/lamp_wall01.tga
    q3map_surfacelight 3000
    q3map_rtx_light 4500 1.0 0.85 0.6      // half as strong again, warm white
    q3map_rtx_glow 2                       // the fitting itself looks twice as bright
    {
        map $lightmap
        rgbGen identity
    }
    {
        map textures/pinn_erd/lamp_wall01.tga
        blendFunc GL_DST_COLOR GL_ZERO
    }
}

textures/pinn_erd/window_clear
{
    surfaceparm trans
    q3map_rtx_material glass
    {
        map textures/pinn_erd/window_clear.tga
        blendFunc blend
    }
}
```

## 3. Keywords

| Keyword | What you write after it | What it does | Limits |
|---|---|---|---|
| `q3map_rtx_material` | a class (section 4) | Sets roughness, shine and metal for that kind of surface. `glass`, `water` and `mirror` also change how light passes through or reflects. | see section 10 |
| `q3map_rtx_roughness` | 0 to 1 | How rough the surface is: 0 is polished, 1 is fully matt. It is the value for the whole surface. Our own generated roughness map for the texture is dropped, unless you give your own with `q3map_rtx_roughnessmap`. | at least 0.1, except a `mirror` |
| `q3map_rtx_specular` | 0 to 1 | How much it shines. 1 is a full shine, like a polished floor. Most stone is around 0.05 to 0.1. | 0 to 1 |
| `q3map_rtx_metalness` | 0 to 1 | How metallic it is. | only with `q3map_rtx_pbr` or `q3map_rtx_basemap` (section 5) |
| `q3map_rtx_pbr` | nothing | Says "my colour texture has no light or shadow painted into it". Only then can a surface be metal. | |
| `q3map_rtx_basemap` | a picture | A colour picture without painted light, used by the RTX renderer only. Stock ET keeps your normal texture. | |
| `q3map_rtx_normalmap` | a picture, then an optional strength | Your normal map, and how strong it is (1 when left out). | strength 0 to 4 |
| `q3map_rtx_roughnessmap` | a picture | A grey roughness map: white is rough, black is polished. | |
| `q3map_rtx_metalmap` | a picture | A grey metal map: white is metal. | only with `q3map_rtx_pbr` or `q3map_rtx_basemap` |
| `q3map_rtx_glowmap` | a picture | The parts that glow. Black everywhere else. | |
| `q3map_rtx_glow` | a number | How bright the glowing parts look, times the normal brightness. The light the surface casts stays the same. 0 hides the glow and its light. | 0 to 4 |
| `q3map_rtx_light` | strength, then an optional colour `r g b` | Makes the surface a light. The strength is in the same units as `q3map_surfacelight`. The colour works like `q3map_lightRGB`. | section 6 |
| `q3map_rtx_nolight` | nothing | The surface casts no light of its own, even with `q3map_surfacelight`. It still looks lit. | |
| `q3map_rtx_stage` | stage number, setting, value | One stage of the shader on its own (section 8). | same limits |
| `q3map_rtx_nopack` | nothing | Ignore our own generated material for this texture (the normal and roughness maps we made for it). | |
| `q3map_rtx_ior`, `q3map_rtx_thickness` | a number | Read but not used yet. A later version will use them for how glass bends light and how thick it is. | |

Pictures are paths in your pk3, as in a shader stage: `textures/pinn_erd/steel_plate_n.tga`. `.tga`, `.jpg`
and `.png` all work, and the renderer finds the file whichever of those you name. Keep them to 2048 x 2048 or
smaller.

## 4. Material classes

`q3map_rtx_material` takes one of these. The numbers are roughness, shine (specular) and metal. They are the
same numbers our generated materials use, so your class and our guess agree.

| Class | Roughness | Shine | Metal |
|---|---|---|---|
| metal | 0.60 | 0.12 | 0 |
| metal with `q3map_rtx_pbr` | 0.35 | 0.5 | 1 |
| plastic | 0.45 | 0.12 | 0 |
| wood | 0.75 | 0.10 | 0 |
| stone | 0.90 | 0.08 | 0 |
| brick | 0.88 | 0.08 | 0 |
| concrete | 0.84 | 0.08 | 0 |
| plaster | 0.88 | 0.06 | 0 |
| tile | 0.50 | 0.16 | 0 |
| gravel | 0.92 | 0.05 | 0 |
| dirt, sand | 0.95 | 0.05 | 0 |
| snow | 0.80 | 0.08 | 0 |
| grass | 0.95 | 0.05 | 0 |
| roof | 0.80 | 0.10 | 0 |
| carpet | 1.00 | 0.02 | 0 |
| cloth | 0.95 | 0.04 | 0 |
| paper | 0.75 | 0.08 | 0 |
| skin | 0.60 | 0.10 | 0 |
| glass | | | light passes through it and bends |
| water | | | drawn as water |
| mirror | 0 | | a true mirror |

A class never makes a solid surface see-through. A decal stays a decal.

Any keyword you add next to the class wins over the class's number. For example, `q3map_rtx_material tile` with
`q3map_rtx_roughness 0.2` and `q3map_rtx_specular 1` is a polished tile floor.

## 5. Why metal needs `q3map_rtx_pbr`

Most ET textures have light and shadow painted into them. A metal surface takes its colour from what it
reflects, not from its texture. So an ordinary ET texture drawn as metal goes dark and loses its painted
detail. The renderer therefore never makes a surface metallic unless you say your picture is fit for it:

- `q3map_rtx_pbr`: "this texture has no painted light", or
- `q3map_rtx_basemap <picture>`: a separate clean colour picture for the RTX renderer only.

Without one of those, `q3map_rtx_metalness` and `q3map_rtx_metalmap` are ignored, with a note in the console.
`q3map_rtx_material metal` then means "shiny but not metallic", which suits painted ET metal well.

## 6. Lights

`q3map_rtx_light <strength> [r g b]` uses the same units as `q3map_surfacelight`. So
`q3map_surfacelight 3000` with `q3map_rtx_light 4500` means "half as strong again with RTX".

- **Colour:** three numbers, as `q3map_lightRGB`. Only their balance matters: `1 0.8 0.6` and `0.5 0.4 0.3`
  are the same warm white. Without a colour, the light keeps the colour the compiler gave it.
- **Limits** (section 10): at most twice the shader's own `q3map_surfacelight`. A surface the compiler did not
  light can be made a light of at most 2500.
- **Your lightmaps still lead.** On ET maps the renderer keeps each surface no brighter than your map's
  lightmaps show it, so the picture stays true to your compile. A stronger RTX light shows most in what the
  lightmaps never held: its reflections, the light on players and moving objects, and its colour on shiny
  floors. To make a room clearly brighter, raise `q3map_surfacelight` and compile again. Shine is held back
  the same way: a polished floor in a dark room stays a modest shine.
- `q3map_rtx_nolight` turns a surface's light off for RTX only. Use it for a lamp texture you used as a
  decoration, where the RTX light spills somewhere you did not want it. It still looks lit.
- `q3map_rtx_glow` changes how bright the surface itself looks, not the light it casts.

## 7. Texture maps

- **Normal map** (`q3map_rtx_normalmap`): the usual tangent-space normal map, blue-ish. It uses the same
  convention as Quake II RTX's own maps and our generated pack: red points right, green points **down** the
  picture ("DirectX style"). A normal map made "OpenGL style" (green up) needs its green channel flipped, or its
  bumps look like dents. The alpha channel counts as metal (white = metal) only with `q3map_rtx_pbr` and no
  `q3map_rtx_metalmap`. Otherwise it is ignored.
- **Roughness map** (`q3map_rtx_roughnessmap`): grey. White is rough, black is polished.
- **Metal map** (`q3map_rtx_metalmap`): grey. White is metal. Needs `q3map_rtx_pbr` or `q3map_rtx_basemap`.
- **Glow map** (`q3map_rtx_glowmap`): the glowing parts in colour, black elsewhere.
- **Base picture** (`q3map_rtx_basemap`): the colour picture without painted light. RTX players see it in place
  of the texture. Stock players keep the texture.

All of these go in your pk3 beside your textures. Stock ET never loads them.

## 8. One stage on its own

A shader with several stages (a floor with a detail layer, a wall with a grime layer) can set each stage apart:

```
q3map_rtx_stage 1 roughness 0.3
q3map_rtx_stage 1 normalmap textures/pinn_erd/grime_n.tga
```

The settings are `normalmap`, `roughnessmap`, `metalmap`, `roughness`, `metalness`, `specular`, `bumpscale`
and `glow`. Stages count from 0, the first `{ }` in the shader. Where a stage shows, its settings replace the
whole surface's.

## 9. Side files, for textures you did not make

To give a **stock** texture keywords (an ET floor, a pak0 wall), do not copy its shader into your own script.
A copied stock shader changes that texture on every map, for every player, and other maps may break. Use a
side file instead. Stock ET never reads side files.

- `maps/<mapname>.rtxshader`: for your map only. It may name any texture your map uses.
- `scripts/<anything>.rtxshader`: for a texture set of your own, on every map that uses it.

The format is the same as a shader, but with keyword lines only:

```
// maps/erdenberg_ga.rtxshader
textures/bunker_sd/concrete_c07bcmp_sand
{
    q3map_rtx_material tile
    q3map_rtx_roughness 0.2
}

textures/lights/light_m25r
{
    q3map_rtx_nolight
}
```

A plain texture with no shader at all works too: just name it as it is named in the editor.

While you work, you can put the map's side file loose in `etmain/maps/<mapname>.rtxshader`. Offline, the game
reads it from there. Online, only files inside pk3s count (section 12).

## 10. What the renderer refuses, and why

Keywords never let an RTX player see something a stock player cannot. That keeps the game fair, and it keeps
your map looking the way you meant it in every renderer. When a keyword is refused, the console says so once per
map, with the file and line:

| You wrote | What happens | Console message |
|---|---|---|
| `glass` or `water` on a surface the game draws solid | ignored | `...: q3map_rtx_material glass ignored on <texture>: the game draws it solid (players without RTX could not see through it)` |
| `mirror` on a shader without `portal` | ignored | `...: q3map_rtx_material mirror ignored on <texture>: only a shader with 'portal' is a mirror in the game ...` |
| roughness under 0.1 (not a mirror) | 0.1 used | `...: q3map_rtx_roughness 0.02 on <texture>: 0.1 used ...` |
| a light over twice `q3map_surfacelight` | capped | `...: q3map_rtx_light 100000 on <texture>: 5000 used (at most 2 times its q3map_surfacelight 2500)` |
| a light over 2500 on a surface with no `q3map_surfacelight` | capped | `...: 2500 used (a surface the compiler did not light: at most pt_rtx_kw_light_new)` |
| glow over 4 | 4 used | `...: q3map_rtx_glow 9 on <texture>: 4 used (0 to 4)` |
| metal without `q3map_rtx_pbr` or `q3map_rtx_basemap` | ignored | `...: q3map_rtx_metalness on <texture> ignored: metal needs a picture with no light painted in ...` |
| a keyword that does not exist | skipped | `...: unknown keyword q3map_rtx_shiny on <texture>, skipped` |
| a keyword inside a stage | skipped | `...: q3map_rtx_roughness inside a stage of <texture>: ignored, and the game without RTX rejects this shader ...` |
| a keyword without the `q3map_` prefix | skipped | `...: rtx_material on <texture>: write q3map_rtx_material - without the q3map_ prefix the game without RTX rejects this shader ...` |

A map can have any number of new lights, but more than 64 surfaces made lights by `q3map_rtx_light` give a
warning, because each one costs frame time.

To make a surface see-through, make it see-through in the game too (a `blendFunc` stage, as any window), then
add `q3map_rtx_material glass`.

## 11. Who wins when several things say something

Highest first, setting by setting:

1. What is typed in the console (`mat ...`) while testing.
2. A map's own `maps/<mapname>.mat` file (for hand tuning; no ET map has one today).
3. Your `maps/<mapname>.rtxshader`.
4. Your `scripts/*.rtxshader`.
5. Your keywords in the shader itself.
6. Our own hand-tuned and generated materials for ET's textures.
7. The renderer's guesses from the shader.

So your keywords beat everything we made for a texture, setting by setting. Anything you leave unsaid keeps
our value.

## 12. Online

- Keywords travel inside your map's pk3, like your shaders. A server that runs your map sends that pk3 to
  players as usual, and every RTX player sees the same thing.
- A downloaded pk3 can only add. Its `scripts/*.rtxshader` can name only the shaders that the downloaded pk3s
  define themselves, never a stock texture, in the same way that a downloaded pk3 can never replace a stock
  shader. The map's own `maps/<mapname>.rtxshader` may name any texture the map uses, because it only applies
  on that map.
- Loose files (`etmain/maps/...`) are read offline only.
- The test switches below are held at their normal values online, for everyone.

## 13. Testing your map

Open the console (`~`) on your map:

- `q3shader <texture>`: the shader as the renderer reads it, and at the end every RTX keyword for it, with the
  file and line each came from.
- `mat print` (aim at the surface) or `mat print <texture>`: the material's values, then which ones your
  keywords gave it.
- `mat keywords` (aim at the surface) or `mat keywords <texture>`: the surface as it looks now, written as
  `q3map_rtx_` lines. Tune it with `mat roughness_override 0.3`, `mat specular_factor 0.5` and so on, then copy
  the lines into your shader. (`mat print` shows the full names of those settings.)
- `pt_rtx_keywords 0` then `map <mapname>` (offline): your map with all keywords left out, to compare. Set it
  back with `pt_rtx_keywords 1` and load the map again.
- Messages: refusals and mistakes print in yellow when the map loads.

Before you release:

- Load the map in **stock ET: Legacy** and check its console for `unknown general shader parameter` or
  `unknown parameter`. There should be none. Look at the surfaces you gave keywords: none should show the
  missing-shader picture (orange and black squares).
- Compile with q3map2 as usual. The keyword lines do not change the compile.

## 14. Questions

**Radiant shows nothing new.** Right: the editor and the compiler skip the keywords. Only the RTX renderer uses
them.

**Do they work on Quake III maps?** Yes, the same lines work in Quake III shaders. The light cap and the
lightmap limit are the same.

**My surface looks the same.** Check the console for a refusal. Check `mat print` to see whether your keyword
arrived. On ET maps the lightmaps limit how much brighter a light or a shine can make things (section 6): a
change shows most on shiny surfaces and where lamps are reflected.

**When do glass thickness and how glass bends light come?** In a later version (`q3map_rtx_ior`,
`q3map_rtx_thickness`). You can write them now. They are read, and used once that version is out.

## What the pictures show

These keywords were tested on etl_adlernest with a test pack, comparing each surface before and after:

- **The lightmaps hold most of it back, by design.** On ET maps the renderer keeps every surface as bright as
  your lightmaps show it, and lets shine add only a little (so the picture stays true to your compile). So in
  normal play a stronger or recoloured lamp and a glossier floor change the picture only slightly. With those
  limits switched off for the test, the same keywords show clearly: the corridor floor turns glossy and takes
  the orange of its recoloured lamps, and the wall shows the ridges of the test normal map.
- **No light** (`q3map_rtx_nolight` on the red strip lamps): the red light they threw on the wall below is
  gone, even in normal play; the strips themselves still glow red.
- **Glass refused** (`q3map_rtx_material glass` on a solid metal floor): the floor is unchanged, and the console
  says why.
- **Our pack left out** (`q3map_rtx_nopack` on a wooden floor): the floor loses our generated bumps and
  roughness and is drawn from its texture alone.
- **`pt_rtx_keywords 0`**: the same picture as without the pack.
- **Stock ET** with the same pack: exactly the same picture as without it, and no shader warnings. With one
  keyword missing its `q3map_` prefix, stock ET draws that whole floor as orange and black squares.
