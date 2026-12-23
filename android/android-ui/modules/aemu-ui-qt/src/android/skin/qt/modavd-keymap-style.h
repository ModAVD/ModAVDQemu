// Copyright 2026 ModAVD contributors
//
// Licensed under the Apache License, Version 2.0 (the "License");
// you may not use this file except in compliance with the License.
// You may obtain a copy of the License at
//
// http://www.apache.org/licenses/LICENSE-2.0
//
// Unless required by applicable law or agreed to in writing, software
// distributed under the License is distributed on an "AS IS" BASIS,
// WITHOUT WARRANTIES OR CONDITIONS OF ANY KIND, either express or implied.
// See the License for the specific language governing permissions and
// limitations under the License.
#pragma once

class QMenu;
class QWidget;

// The look of the key mapping windows: the title bar's and the manager's
// colours. A button gets its part from the property "role": primary, tonal,
// plain (no frame) or danger; a label from note, heading or warning. Without
// one it is an ordinary button or text.
namespace modavd::keymap {

// Dresses a window of its own; what it opens as its child follows.
void dress(QWidget* window);
// Menus are round, which takes more than a style sheet.
void dress(QMenu* menu);
void setRole(QWidget* widget, const char* role);

}  // namespace modavd::keymap
