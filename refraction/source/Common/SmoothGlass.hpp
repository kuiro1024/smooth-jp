#pragma once

// What Smooth (the shell) and this build agree on. Smooth has the same names in crates/platform/src/refract.rs.
namespace OpenGlass::SmoothGlass
{
	// On DWM's notification window while the glass works.
	inline constexpr wchar_t ReadyProperty[] = L"Smooth.Refraction.Ready";
	inline constexpr unsigned Version = 11;
	// On a marked window: the radius of its corners, in sixteenths of a physical pixel, plus 1. Above
	// these 16 bits, in 8 more: how much of the glass is missing while it comes or goes, 0 for all there, 255 for gone.
	// The bit after those: white text lies on it, so what is very bright behind is held back.
	// And the next: frosted, what is behind is blurred until only its colours are left.
	// And the next: a lens. It lies above what is written, which stays sharp in the middle and is mirrored in the edge.
	// And the next: a dock. Nothing is written on it, so its edge bends what is behind Deep times as far.
	// And the next: a window over one screen that magnifies it (ZoomProperty). Nothing bends and
	// nothing is tinted in it.
	inline constexpr float Deep = 2.1f;
	inline constexpr wchar_t RadiusProperty[] = L"Smooth.Refraction.Radius";
	// How many pieces of glass there are in the window. Without it the window itself is the glass.
	inline constexpr wchar_t PiecesProperty[] = L"Smooth.Refraction.Pieces";
	inline constexpr unsigned MostPieces = 40;
	// Two for each, with its number behind the name. A piece is the image of an upright one under the matrix (w s; s h).
	// Place: its middle x and y from the corner of the window plus 1024 pixels, its width and its height, all in 1/8 pixel
	// and 16 bits. Shape: w and h in 1/8192 and 16 bits, s in 1/16384 plus 32768, and the radius in 1/8 pixel plus 1.
	inline constexpr wchar_t PlaceProperty[] = L"Smooth.Refraction.Place.";
	inline constexpr wchar_t ShapeProperty[] = L"Smooth.Refraction.Shape.";
	// The point that stays where it is, x and y from the corner of the screen in 1/4 pixel, and how much larger everything
	// around it is, in 1/1024. 16 bits each.
	inline constexpr wchar_t ZoomProperty[] = L"Smooth.Refraction.Zoom";
	struct Piece
	{
		float x, y, width, height;	// the middle, from the corner of the window
		float radius;
		float w, h, s;	// the matrix
	};
}
