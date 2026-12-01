#pragma once
#include <string>

namespace coop::ui {

void RenderOverlay();   // status line, the contest's board, flow status, debug text
// A message box in the upper middle (a mission or cutscene waiting for the partner): call from Module::OnRender each frame
// it should show; flow status (connecting, waiting for the world) takes precedence.
void SetStatusBox(const std::string& text, const std::string& hint = "");


// A contest of two players (features/story/contest): its board on top of the screen. Call from Module::OnRender each frame
// it should show.
struct ContestRow {
    std::string name, value;
    bool leads = false;  // ahead now (or the winner)
};
struct ContestBoard {
    std::string title;  // the activity
    ContestRow me, them;
    std::string wait, how;  // our game not started yet: the time left to start it, and how
    int verdict = 0;        // the result: 1 we won, -1 the other one did, 2 a draw; 0 the contest goes on
};
void SetContestBoard(const ContestBoard& board);

}  // namespace coop::ui
