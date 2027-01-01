/* Livestage - GPL-2.0. OBS-facing hooks for the dock. */
#include "livestage-dock.hpp"
#include <obs.h>
#include <obs-frontend-api.h>
#include <QStringList>

namespace livestage {

void create_dock()
{
	static LivestageDock *dock = nullptr;
	if (dock)
		return;
	dock = new LivestageDock();
	if (!obs_frontend_add_dock_by_id("livestageDock", "Livestage", dock)) {
		delete dock;
		dock = nullptr;
	}
}

QStringList audio_source_names()
{
	QStringList names;
	obs_enum_sources(
		[](void *param, obs_source_t *src) {
			if ((obs_source_get_output_flags(src) & OBS_SOURCE_AUDIO) && !obs_source_removed(src))
				static_cast<QStringList *>(param)->append(QString::fromUtf8(obs_source_get_name(src)));
			return true;
		},
		&names);
	names.removeDuplicates();
	names.sort();
	return names;
}

} // namespace livestage
