/*
TG Check: the board mode. Every part of the window is a rounded card: the
chats list, the chat, the side profile and the side music player. Hold the
mouse still on a card: a ring fills around the cursor, and when it is full
the window turns into a board where the cards are dragged to their places
(the chat and the list swapped, the music player at the left of the chat).
The order is kept; the widths adapt as before.
*/
#pragma once

#include "base/flat_map.h"

class MainWidget;

namespace Window::Board {

enum class Block {
	List,
	Chat,
	Third,
	Music,
};

[[nodiscard]] const std::vector<Block> &Order();
[[nodiscard]] bool IsDefaultOrder();
void SetOrder(std::vector<Block> order);
[[nodiscard]] rpl::producer<> OrderChanges();

// A card taken to the top of the window: the chats list (as a row of
// userpics) or the music player (as a wide bar).
[[nodiscard]] std::optional<Block> Top();
void SetTop(std::optional<Block> block);
[[nodiscard]] bool CanBeTop(Block block);
[[nodiscard]] int TopHeight();
// The layout differs from the usual one: a changed order or a top card.
[[nodiscard]] bool Changed();

// The left edges of the present cards (absent ones have width 0): the
// cards in the order, the chat takes the rest, "margin" between them and
// at both sides.
[[nodiscard]] base::flat_map<Block, std::pair<int, int>> Place(
	const base::flat_map<Block, int> &widths,
	int totalWidth,
	int margin);

// The hold on the cards and the board itself, over the main widget.
void Setup(
	not_null<QWidget*> main,
	Fn<base::flat_map<Block, QRect>()> cards,
	Fn<void()> relayout);

} // namespace Window::Board
