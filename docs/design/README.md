# GTK + Matugen greeter concept

**Status:** visual direction only; not an implementation specification for authentication or display lifecycle.

![GTK and Matugen greeter concept](gtk-matugen-login.svg)

## Design intent

A calm, wallpaper-led login experience with a restrained translucent authentication surface. The visual language takes cues from GTK/libadwaita: clear hierarchy, readable typography, consistent rounded controls, generous spacing, visible focus, and distinct primary/secondary actions.

## Layout

- Top center: date and time.
- Top right: accessibility, keyboard, network, and power/status affordances.
- Center: user identity, greeting, password entry, primary unlock action, and switch-user action.
- Below the card: power off, restart, and suspend.
- Bottom corners: distribution/session identity and accessibility menu.


## Material 3 Expressive direction

![Material 3 Expressive Matugen greeter concept](m3-expressive-matugen-login.svg)

A second, deliberately more expressive layout direction explores oversized time typography, sculptural surfaces, bolder rounded actions, and a more vivid palette. Its purple, pink, and blue colors are illustrative; production colors must come from Matugen semantic roles rather than fixed values.

The expressive layout is a sibling option, not a replacement for the GTK/HIG-inspired direction. Both should share the same palette contract, authentication backend, accessibility expectations, and separation of login, session, and power actions. Expressive geometry and decorative treatment must never reduce keyboard clarity, focus visibility, contrast, or control discoverability.

## Matugen contract

Matugen supplies semantic color roles; it does not choose geometry or layout. The theme should consume generated roles such as:

- `surface`, `surface_container`, `surface_container_high`
- `on_surface`, `on_surface_variant`
- `primary`, `on_primary`
- `outline`, `outline_variant`
- `error`, `on_error`

The initial teal accent in the concept is illustrative, not a hard-coded production palette. The same layout must remain coherent with teal, Gruvbox, purple, blue, green, and light/dark Matugen schemes.

## GTK/HIG-inspired requirements

- Keep the password field and primary action visually obvious and keyboard accessible.
- Use a consistent spacing scale and control heights; avoid decorative controls that resemble actionable controls.
- Provide visible keyboard focus and sufficient contrast over arbitrary wallpapers.
- Keep authentication, session selection, and power actions in separate visual groups.
- Use restrained blur/translucency and provide a legible opaque fallback.
- Do not rely on color alone for status or errors.
- Keep wallpaper, avatar, and layout independent of the generated palette.

## Scope boundary

This is a design reference. It does not add or change PAM, D-Bus, logind, session, VT, or GNOME compatibility behavior. Existing SDDM themes and the Stage 5 switch-user work remain unaffected.

Tracked in [issue #3](https://github.com/SakibShahariar/sddm-for-gnome/issues/3).
