#pragma once

#include <string>

// StarPhoneAPI game side: answers Fetch requests, runs the allowed Actions and publishes the topics apps subscribed
// to (apps/ext.cpp queues them, see StarPhoneAPI.h). Game thread unless noted.
//
// Performance: nothing is computed unless an app asks. Answers are cached per key for a short time (one build serves
// every app asking within it), at most a few uncached keys are built per frame, disk work (book text, photo lists)
// runs on a worker thread, and topics are checked only while some app subscribes to them.
namespace ExtData
{
	void Tick();  // every frame (cheap when nothing is asked)

	// topic hooks from the phone's own polls (main.cpp); they do nothing unless an app subscribed
	void QuestChange(int a_kind, const std::string& a_quest, const std::string& a_goal);  // 1 new, 2 done, 3 failed
	void LevelUp(int a_level);
	void PhotoTaken(const std::string& a_source);  // "phone" / "photo_mode"
}
