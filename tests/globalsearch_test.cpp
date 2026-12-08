/* This file is part of Clementine.

   Clementine is free software: you can redistribute it and/or modify
   it under the terms of the GNU General Public License as published by
   the Free Software Foundation, either version 3 of the License, or
   (at your option) any later version.

   Clementine is distributed in the hope that it will be useful,
   but WITHOUT ANY WARRANTY; without even the implied warranty of
   MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
   GNU General Public License for more details.

   You should have received a copy of the GNU General Public License
   along with Clementine.  If not, see <http://www.gnu.org/licenses/>.
*/

#include "globalsearch/globalsearch.h"

#include <QUrl>

#include "globalsearch/simplesearchprovider.h"
#include "gtest/gtest.h"
#include "test_utils.h"

namespace {

// A SimpleSearchProvider whose items are set by the test.
class FakeSimpleSearchProvider : public SimpleSearchProvider {
 public:
  FakeSimpleSearchProvider() : SimpleSearchProvider(nullptr, nullptr) {}

  void SetItemsForTest(const ItemList& items) { SetItems(items); }

 protected:
  void RecreateItems() override {}
};

TEST(GlobalSearchTest, NormaliseSuggestionsDropsRepeats) {
  const QStringList suggestions = GlobalSearch::NormaliseSuggestions(
      {"Muse", "Drones", " muse ", "MUSE", "drones", "Gorillaz", "", "  ",
       "The  Dark Zone", "the dark zone"});
  EXPECT_EQ(QStringList({"muse", "drones", "gorillaz", "the dark zone"}),
            suggestions);
}

TEST(GlobalSearchTest, SimpleSearchProviderSuggestsEachItemOnce) {
  FakeSimpleSearchProvider provider;
  provider.SetItemsForTest(
      {{"SomaFM The Dark Zone", QUrl("http://example.com/1"), "The Dark Zone"},
       {"SomaFM Drone Zone", QUrl("http://example.com/2"), "Drone Zone"},
       {"Secret Agent", QUrl("http://example.com/3")},
       {"secret agent", QUrl("http://example.com/4")}});

  // Asking for more than there are gives each item's term once: its keyword
  // where it has one, else its title, and one of two titles differing only in
  // case.
  QStringList suggestions = provider.GetSuggestions(10);
  suggestions.sort(Qt::CaseInsensitive);
  ASSERT_EQ(3, suggestions.count());
  EXPECT_EQ("Drone Zone", suggestions[0]);
  EXPECT_EQ(0, suggestions[1].compare("secret agent", Qt::CaseInsensitive));
  EXPECT_EQ("The Dark Zone", suggestions[2]);
}

TEST(GlobalSearchTest, SimpleSearchProviderLimitsSuggestions) {
  FakeSimpleSearchProvider provider;
  provider.SetItemsForTest({{"One", QUrl("http://example.com/1")},
                            {"Two", QUrl("http://example.com/2")},
                            {"Three", QUrl("http://example.com/3")}});

  const QStringList suggestions = provider.GetSuggestions(2);
  ASSERT_EQ(2, suggestions.count());
  EXPECT_NE(suggestions[0], suggestions[1]);
}

}  // namespace
