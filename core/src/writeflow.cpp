#include "writeflow.h"
#include "userprompts.h"

bool stateMovedSince(UserPrompts& prompts, Repository& repository, const Repository::StateStamp& stamp)
{
	if (repository.stateMatches(stamp))
		return false;

	prompts.notice(QObject::tr("Repository changed"),
		QObject::tr("The repository changed while the dialog was open, so nothing was done.\n"
		   "Review the new state and retry."));
	repository.refresh();
	return true;
}
