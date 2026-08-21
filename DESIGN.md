---
name: esp32-remote
description: A calm service console for learning and translating Bluetooth remotes
colors:
  canvas: "oklch(17% .018 255)"
  surface: "oklch(22% .025 255)"
  surface-raised: "oklch(31% .04 255)"
  text: "oklch(96% .01 255)"
  text-muted: "oklch(72% .03 255)"
  accent: "oklch(77% .14 245)"
  accent-strong: "oklch(82% .12 245)"
  success: "oklch(78% .13 155)"
  warning: "oklch(83% .13 80)"
  danger: "oklch(72% .18 15)"
  outline: "oklch(39% .045 255)"
typography:
  headline:
    fontFamily: "-apple-system, BlinkMacSystemFont, Segoe UI, system-ui, sans-serif"
    fontSize: "1.5rem"
    fontWeight: 700
    lineHeight: 1.2
  title:
    fontFamily: "-apple-system, BlinkMacSystemFont, Segoe UI, system-ui, sans-serif"
    fontSize: "1.125rem"
    fontWeight: 650
    lineHeight: 1.3
  body:
    fontFamily: "-apple-system, BlinkMacSystemFont, Segoe UI, system-ui, sans-serif"
    fontSize: "1rem"
    fontWeight: 400
    lineHeight: 1.5
  label:
    fontFamily: "-apple-system, BlinkMacSystemFont, Segoe UI, system-ui, sans-serif"
    fontSize: "0.875rem"
    fontWeight: 650
    lineHeight: 1.3
rounded:
  sm: "6px"
  md: "10px"
  lg: "14px"
spacing:
  xs: "4px"
  sm: "8px"
  md: "16px"
  lg: "24px"
  xl: "32px"
components:
  button-primary:
    backgroundColor: "{colors.accent}"
    textColor: "{colors.canvas}"
    typography: "{typography.label}"
    rounded: "{rounded.md}"
    padding: "12px 18px"
    height: "44px"
  button-secondary:
    backgroundColor: "{colors.surface-raised}"
    textColor: "{colors.text}"
    typography: "{typography.label}"
    rounded: "{rounded.md}"
    padding: "12px 18px"
    height: "44px"
  input:
    backgroundColor: "{colors.surface}"
    textColor: "{colors.text}"
    typography: "{typography.body}"
    rounded: "{rounded.md}"
    padding: "11px 12px"
    height: "44px"
---

# Design system: ESP32 REMOTE

## Overview

**Creative direction: "The remote service console"**

The interface feels like a carefully designed service instrument used beside
Bluetooth-controlled equipment. It is low luminance without becoming black, dense
enough for diagnostics, and quiet enough that capture instructions and device
state remain dominant.

It rejects decorative smart-home dashboards, gaming RGB, glass surfaces and
generic grids of interchangeable cards. Familiar controls, direct language and
visible progress make the product disappear into the physical task.

**Key Characteristics:**

- Restrained cool-blue accent used only for actions and selection
- Tonal surface layering instead of decorative shadows
- Explicit success, warning, danger and unknown treatments
- Phone-first structure with desktop density where space permits

## Colors

The palette uses blue-tinted charcoal surfaces with a moderate cornflower
accent that remains legible in a dark room.

### Primary

- **Service Blue** (`oklch(77% .14 245)`): primary actions, active steps and focus rings.
- **Lit Service Blue** (`oklch(82% .12 245)`): hover and high-emphasis selected states.

### Neutral

- **Console Canvas** (`oklch(17% .018 255)`): page background.
- **Equipment Surface** (`oklch(22% .025 255)`): controls, navigation and grouped content.
- **Raised Equipment** (`oklch(31% .04 255)`): selected rows and secondary buttons.
- **Instrument Text** (`oklch(96% .01 255)`): primary text.
- **Muted Reading** (`oklch(72% .03 255)`): supporting labels and diagnostic metadata.
- **Panel Outline** (`oklch(39% .045 255)`): boundaries and dividers.

### Named Rules

**The Evidence Colour Rule.** Success, warning and danger colours describe
measured state only. Unknown state uses neutral text and an explicit label.

## Typography

**Display Font:** system sans-serif stack
**Body Font:** system sans-serif stack

**Character:** Native, compact and dependable. Weight and spacing create the
hierarchy, not a decorative font.

### Hierarchy

- **Headline** (700, 1.5rem, 1.2): page and major task titles.
- **Title** (650, 1.125rem, 1.3): steps, profile names and section headings.
- **Body** (400, 1rem, 1.5): instructions and results, capped near 70ch.
- **Label** (650, 0.875rem, 1.3): buttons, status labels and compact metadata.

### Named Rules

**The Plain Reading Rule.** Protocol detail may be dense, but instructions use
short sentences and define every physical action.

## Elevation

The system is flat by default. Depth comes from neighbouring tonal surfaces,
one-pixel outlines and spacing. Shadows are reserved for temporary overlays
that cannot be expressed inline.

### Named Rules

**The Tonal Layer Rule.** Never stack decorative cards. Use a single grouped
surface, dividers and alignment before introducing another container.

## Components

### Buttons

- **Shape:** compact rounded rectangle (`10px`) with a minimum `44px` height.
- **Primary:** Service Blue, Console Canvas text and `12px 18px` padding.
- **Hover / Focus:** Lit Service Blue on hover; a visible two-pixel focus ring
  with an offset. Active state moves through colour, not layout.
- **Secondary:** Raised Equipment background with an outline on hover.

### Chips

- **Style:** compact status text with a full one-pixel outline.
- **State:** use text plus an icon or dot; colour alone never communicates state.

### Cards / Containers

- **Corner Style:** `14px` only for major task groups.
- **Background:** Equipment Surface or Raised Equipment, never transparent blur.
- **Shadow Strategy:** none at rest.
- **Border:** one-pixel Panel Outline when separation is required.
- **Internal Padding:** `16px` on phones and `24px` on wider layouts.

### Inputs / Fields

- **Style:** Equipment Surface, one-pixel outline, `10px` radius and `44px`
  minimum height.
- **Focus:** Service Blue outline and focus ring.
- **Error / Disabled:** error text is explicit; disabled controls reduce contrast
  but retain readable labels.

### Navigation

Learner navigation is a numbered stepper with current, complete and blocked
states. Runtime navigation is a compact target list that collapses into a
native select on narrow screens.

### Capture Timeline

Each trial is a row with sequence number, elapsed time, observed report summary
and confidence contribution. Repeated advertisements collapse under one press
boundary rather than appearing as visual noise.

## Do's and Don'ts

### Do:

- **Do** keep controls at least `44px` high with visible focus treatment.
- **Do** state whether power is on, off or unknown in text.
- **Do** keep destructive or disruptive actions inline with their confirmation.
- **Do** use the Service Blue accent only for actions, focus and current selection.

### Don't:

- **Don't** resemble a decorative smart-home dashboard, gaming RGB control
  panel, generic card-grid admin template or neon cyberpunk Bluetooth utility.
- **Don't** use glassmorphism, gradients or novelty controls.
- **Don't** use a coloured border stripe as a callout.
- **Don't** animate layout properties or add motion that does not explain state.
- **Don't** hide capture evidence behind a modal.
