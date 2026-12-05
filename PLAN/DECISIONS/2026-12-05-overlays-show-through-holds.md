# Overlays show through holds at the held frame (user, 2026-12-05)

Supersedes M432 - Overlays Off The Render Path's rule "a FrameHold shows the overlay only on the held frame" (2026-11-14).

Any node the overlay path treats as a hold — a FrameHold, or any node whose input reads one constant frame, such as CardProject25D with Hold Source on — shows the upstream overlay on every viewer frame, drawn as it is on the held frame. It stays editable: a drag edits the shape at the held frame, which is the frame the render reads.

Asked while M437 - CardProject25D's GUI test found a Roto overlay hidden through Hold Source. The user chose "all holds, editable" over a view-only (dimmed, locked) variant and over a CardProject25D-only change.
