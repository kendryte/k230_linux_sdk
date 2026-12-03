#ifndef _KD_RTSP_CLIENT_H
#define _KD_RTSP_CLIENT_H

#include <unistd.h>
#include <memory>

class IOnAudioData {
  public:
    virtual ~IOnAudioData() {}
    virtual void OnAudioStart() = 0;
    virtual void OnAudioData(const uint8_t *data, size_t size, uint64_t timestamp) = 0;
};

class IOnBackChannel {
  public:
    virtual ~IOnBackChannel() {}
    virtual void OnBackChannelStart() = 0;
};

class IOnVideoData {
  public:
    enum VideoType {VideoTypeInvalid, VideoTypeH264, VideoTypeH265};
    virtual ~IOnVideoData() {}
    virtual void OnVideoType(VideoType type, uint8_t *extra_data, size_t extra_data_size) = 0;
    virtual void OnVideoData(const uint8_t *data, size_t size, uint64_t timestamp, bool keyframe) = 0;
};

/*
 * What OnRtspClientEvent() is told.
 *
 * The client reopens the stream on its own, so Disconnected is not the end of
 * anything - it says the pictures have stopped for a while. Every Disconnected
 * is followed by either Connected, once the link is back, or Stopped. Stopped
 * is the only one that means no more data will ever arrive.
 */
enum RtspClientEventType {
    RtspClientDisconnected = 0, // link lost, reopening
    RtspClientStopped = 1,      // out of attempts, or the stream reached its end
    RtspClientConnected = 2,    // playing: the first time, and after every reconnect
};

class IRtspClientEvent {
  public:
    virtual ~IRtspClientEvent() {}
    virtual void OnRtspClientEvent(int event) = 0; // RtspClientEventType
};

struct RtspClientInitParam {
    IOnVideoData *on_video_data{nullptr};
    IOnAudioData *on_audio_data{nullptr};
    IOnBackChannel *on_backchannel{nullptr};
    IRtspClientEvent *on_event{nullptr};

    /*
     * How many times to reopen the stream by itself. -1, the default, is
     * forever: a camera unplugged for an hour comes back on its own, and so
     * does one that was not up yet when Open() was called. 0 turns reconnecting
     * off, which is the old behaviour of this library.
     *
     * The count is spent on consecutive failures and goes back to full every
     * time the stream plays again.
     */
    int reconnect_attempts{-1};

    /* Delay before the first retry; it doubles up to the second value. */
    unsigned reconnect_delay_ms{1000};
    unsigned reconnect_max_delay_ms{5000};
};

class KdRtspClient {
  public:
    KdRtspClient();
    ~KdRtspClient();

    int Init(const RtspClientInitParam &param);
    void DeInit();
    int Open(const char *url);
    void Close();

    int SendAudioData(const uint8_t *data, size_t size, uint64_t timestamp);

  private:
    KdRtspClient(const KdRtspClient &) = delete;
    KdRtspClient& operator=(const KdRtspClient &) = delete;

  private:
    class Impl;
    std::unique_ptr<Impl> impl_{nullptr};
};

#endif // _KD_RTSP_CLIENT_H