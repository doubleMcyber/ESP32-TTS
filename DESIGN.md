# Embedded interface design

## Direction

The page is a compact lab instrument, not a product landing page. Its visual
hierarchy follows the physical task: type bounded text or choose a known phrase, synthesize it on
the board, play the WAV, then inspect evidence. The live state transition is
the memorable visual element.

## Color

Use neutral gray surfaces selected by `prefers-color-scheme`, with one green
accent reserved for the primary action, current state, focus, and valid
measurements. Errors use a separate semantic red only when an error exists.
Do not use gradients, glows, or decorative color.

## Type

Use the operating system sans-serif stack for prose and controls. Use the
operating system monospace stack only for hashes, byte counts, timings, and
other measured values. Headings stay compact; data carries the hierarchy.

## Layout

Use a two-column operator/evidence layout on wide screens and one column below
959 px. Group controls and telemetry with spacing and sparse 1 px dividers.
Use 12 px radii for functional panels and controls; pills are limited to small
state markers.

## Interaction

The primary button is the only emphasized action. It has hover, active,
disabled, keyboard-focus, loading, ready, and error states. The visible status
must progress through REQUEST READY, ON-DEVICE SYNTHESIS, and WAV READY without
claiming an unobservable boundary inside the blocking device request. Motion is
limited to brief state feedback and is removed under `prefers-reduced-motion`.

## Content rules

- State that the phone or Mac is only the keyboard, display, and speaker.
- State that text is bounded and the pinned phonemizer runs on the ESP32.
- Label scalar, SIMD, and dual-core execution accurately.
- Never imply unrestricted language support, natural voice quality, or internet use.
- All assets, CSS, JavaScript, and audio endpoints must be served by the board.
