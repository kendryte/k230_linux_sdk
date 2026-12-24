/*
 * A file standing in for a network stream.
 *
 * The pipeline was built around RTSP, and an RTSP source has properties a
 * file does not: it arrives at its own pace, it can drop out, and it never
 * ends. Debugging against one means keeping a server running and accepting
 * that no two runs see the same bytes.
 *
 * FileSource gives the same shape - access units out of pop(), one picture
 * each, Annex B with the parameter sets in front of every keyframe - from an
 * mp4 or a transport stream, which is repeatable. libmux does the container
 * work; what is left here is pacing and looping.
 *
 * MediaSource is the two-way switch in front of both. It exists so that
 * rtsp_source.cpp can stay byte for byte identical in every demo that uses
 * it: giving RtspSource a base class would have been tidier and would have
 * broken that.
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#ifndef FILE_SOURCE_H
#define FILE_SOURCE_H

#include <memory>
#include <string>

#include "rtsp_source.h"

extern "C" {
#include "mux.h"
}

struct FileOpts {
	/*
	 * How fast to hand pictures over, as a multiple of real time. 1.0
	 * plays at the speed the file says; 0 hands the next one over as soon
	 * as it is asked for, which is what a throughput test wants and what
	 * makes a thirty second run cover three minutes of video.
	 */
	double rate = 1.0;

	/* Start again at the first keyframe on reaching the end. On by
	 * default: a file stands in for a camera here, and a camera does not
	 * stop after three minutes. */
	bool loop = true;
};

class FileSource {
    public:
	~FileSource();

	bool open(const std::string &path, const FileOpts &opts);
	void close();

	bool pop(AccessUnit &out);
	void resync();

	IOnVideoData::VideoType codec() const;
	void hinted_size(unsigned *width, unsigned *height) const;
	bool ended() const;

	unsigned long queued_total() const;
	unsigned long dropped() const;
	unsigned depth() const;

	/** What the container turned out to be, for the startup line. */
	const char *format_name() const;
	/** Length in seconds, 0 when the container does not say. */
	double duration() const;
	unsigned long loops() const;

    private:
	bool read_next();

	kd_demux *d_ = nullptr;
	FileOpts opts_;

	IOnVideoData::VideoType codec_ = IOnVideoData::VideoTypeInvalid;
	unsigned width_ = 0, height_ = 0;
	unsigned video_track_ = 0;
	double duration_ = 0;

	AccessUnit next_;
	bool have_next_ = false;
	/* Decode timestamp of the pending access unit, microseconds from the
	 * start of the file. Pacing follows this rather than the presentation
	 * time: the decoder is fed in decode order. */
	int64_t next_dts_ = 0;

	bool first_ = true;
	int64_t base_pts_ = 0; /* so the first picture comes out at zero */
	int64_t base_dts_ = 0;
	/* Added to every timestamp after a loop, so they keep rising. */
	int64_t loop_offset_ = 0;
	double started_ = 0;

	bool ended_ = false;
	unsigned long total_ = 0;
	unsigned long dropped_ = 0;
	unsigned long loops_ = 0;
};

/*
 * Whichever of the two the URL named. Everything the player asks of a source
 * is here; a file quietly answers "no" to the questions only a network
 * stream can be asked.
 */
class MediaSource {
    public:
	/** True when @url is a file path rather than a network URL. */
	static bool is_file(const std::string &url);

	bool open(const std::string &url, const FileOpts &opts);
	void close();

	bool pop(AccessUnit &out);
	void resync();

	IOnVideoData::VideoType codec() const;
	void hinted_size(unsigned *width, unsigned *height) const;
	bool ended() const;
	bool reconnecting() const;

	unsigned long queued_total() const;
	unsigned long dropped() const;
	unsigned long reconnects() const;
	unsigned depth() const;

	bool from_file() const
	{
		return file_ != nullptr;
	}
	const FileSource *file() const
	{
		return file_.get();
	}

    private:
	std::unique_ptr<RtspSource> rtsp_;
	std::unique_ptr<FileSource> file_;
};

#endif /* FILE_SOURCE_H */
