/*
 * What the configuration page is allowed to ask the box to do.
 *
 * The third seam, alongside ISignaling and IMediaEgress, and it exists for
 * the same reason: the HTTP server never touches the pipeline. Everything
 * here is called on the signaling thread and is expected to hand the work to
 * the main loop and wait for it, because the scale engine, the decoder and
 * DRM are the main loop's alone.
 *
 * Everything crosses as JSON text. The web side has no idea what a channel
 * is made of - it moves a document between a browser and the thing that
 * knows - so adding a field to the configuration never means touching this
 * file or anything under web/.
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#ifndef AIBOX_WEB_CONFIG_API_H
#define AIBOX_WEB_CONFIG_API_H

#include <string>
#include <vector>

class IConfigTarget {
    public:
	virtual ~IConfigTarget() = default;

	/** The configuration as it stands, in the form it is stored in. */
	virtual std::string get_config() = 0;

	/**
	 * Replace all of it.
	 *
	 * Returns false with @errors holding one line per problem, written for
	 * whoever is looking at the page. Nothing is saved and nothing is
	 * rebuilt when it returns false, so a document that does not make
	 * sense leaves the box running exactly as it was.
	 *
	 * On success this does not return until the pipeline has been rebuilt,
	 * which takes a second or two.
	 */
	virtual bool put_config(const std::string &json,
				std::vector<std::string> *errors) = 0;

	/** The kmodels installed on the board, as a JSON array of paths, so
	 *  that the page can offer a list rather than a text box. */
	virtual std::string list_models() = 0;

	/** False when the configuration file cannot be written, which the page
	 *  shows instead of letting someone save into nowhere. */
	virtual bool config_writable() = 0;
};

/*
 * The same calls as the HTTP server sees them, plus the one the web console
 * answers out of its own records rather than passing on.
 *
 * Two interfaces and not one because the two sides are different objects:
 * the console knows what every channel is doing - it is told, once a second,
 * by the main loop - while only the pipeline can say what the configuration
 * is or change it. The server asks one object for both and does not care
 * which of them the answer came from.
 */
class IConfigPage {
    public:
	virtual ~IConfigPage() = default;

	virtual std::string get_config() = 0;
	virtual bool put_config(const std::string &json,
				std::vector<std::string> *errors) = 0;
	virtual std::string list_models() = 0;
	virtual bool config_writable() = 0;

	/** What the pipeline is doing now, as JSON: one entry per channel,
	 *  plus what the board is spending. */
	virtual std::string get_state() = 0;
};

#endif /* AIBOX_WEB_CONFIG_API_H */
