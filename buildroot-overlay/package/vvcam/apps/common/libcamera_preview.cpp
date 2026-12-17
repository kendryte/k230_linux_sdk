#include "libcamera_preview.h"

extern "C" {
#include "topology.h"
#include "v4l2_preview.h"
}

#include <atomic>
#include <cerrno>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <map>
#include <mutex>
#include <string>
#include <vector>

#include <fcntl.h>
#include <signal.h>
#include <termios.h>
#include <unistd.h>
#include <sys/mman.h>
#include <sys/time.h>

#include <libcamera/camera.h>
#include <libcamera/camera_manager.h>
#include <libcamera/control_ids.h>
#include <libcamera/controls.h>
#include <libcamera/formats.h>
#include <libcamera/framebuffer.h>
#include <libcamera/framebuffer_allocator.h>
#include <libcamera/request.h>
#include <libcamera/stream.h>

#include <display.h>
#include <drm_fourcc.h>
#include <xf86drm.h>
#include <xf86drmMode.h>

using namespace libcamera;

static std::atomic<int> g_stop;

static void on_signal(int)
{
	g_stop = 1;
}

struct StdinKeys {
	bool active = false;
	bool termios_saved = false;
	struct termios saved {};
	int flags = -1;

	void enable()
	{
		flags = fcntl(STDIN_FILENO, F_GETFL, 0);
		if (flags >= 0)
			fcntl(STDIN_FILENO, F_SETFL, flags | O_NONBLOCK);
		if (isatty(STDIN_FILENO) && tcgetattr(STDIN_FILENO, &saved) == 0) {
			struct termios raw = saved;
			raw.c_lflag &= ~(ICANON | ECHO);
			raw.c_cc[VMIN] = 0;
			raw.c_cc[VTIME] = 0;
			if (tcsetattr(STDIN_FILENO, TCSANOW, &raw) == 0)
				termios_saved = true;
		}
		active = true;
	}

	void restore()
	{
		if (!active)
			return;
		if (termios_saved)
			tcsetattr(STDIN_FILENO, TCSANOW, &saved);
		if (flags >= 0)
			fcntl(STDIN_FILENO, F_SETFL, flags);
		active = false;
	}

	int poll()
	{
		char key;
		int found = 0;

		while (read(STDIN_FILENO, &key, 1) > 0) {
			if (key == 'q' || key == 'Q')
				return 'q';
			if (key == 'd' || key == 'D')
				found = 'd';
		}
		return found;
	}

	~StdinKeys()
	{
		restore();
	}
};

static unsigned align_down(unsigned value, unsigned align)
{
	return value & ~(align - 1);
}

static bool read_first_line(const std::string &path, std::string *text)
{
	std::ifstream input(path);
	if (!input)
		return false;
	std::getline(input, *text);
	while (!text->empty() && (text->back() == '\n' || text->back() == '\r'))
		text->pop_back();
	return !text->empty();
}

struct MappedFd {
	void *address = MAP_FAILED;
	size_t length = 0;
};

static void *plane_address(std::map<int, MappedFd> &mapped, const FrameBuffer::Plane &plane)
{
	const int fd = plane.fd.get();
	auto it = mapped.find(fd);
	if (it == mapped.end()) {
		size_t length = static_cast<size_t>(plane.offset) + plane.length;
		const off_t end = lseek(fd, 0, SEEK_END);
		if (end > 0 && static_cast<size_t>(end) > length)
			length = static_cast<size_t>(end);
		void *address = mmap(nullptr, length, PROT_READ, MAP_SHARED, fd, 0);
		if (address == MAP_FAILED)
			return nullptr;
		mapped.emplace(fd, MappedFd{ address, length });
		it = mapped.find(fd);
	}
	if (plane.offset + plane.length > it->second.length)
		return nullptr;
	return static_cast<uint8_t *>(it->second.address) + plane.offset;
}

static void copy_nv12(uint8_t *dst, unsigned dst_stride,
		       const uint8_t *src_y, unsigned src_y_stride,
		       const uint8_t *src_uv, unsigned src_uv_stride,
		       unsigned width, unsigned height)
{
	for (unsigned y = 0; y < height; y++)
		memcpy(dst + y * dst_stride, src_y + y * src_y_stride, width);

	uint8_t *dst_uv = dst + static_cast<size_t>(dst_stride) * height;
	for (unsigned y = 0; y < height / 2; y++)
		memcpy(dst_uv + y * dst_stride, src_uv + y * src_uv_stride, width);
}

static int write_nv12(const char *path, const uint8_t *src, unsigned stride,
		       unsigned width, unsigned height)
{
	FILE *fp = fopen(path, "wb");
	const uint8_t *uv;
	unsigned y;

	if (!fp)
		return -1;
	for (y = 0; y < height; y++) {
		if (fwrite(src + static_cast<size_t>(y) * stride, 1, width, fp) != width) {
			fclose(fp);
			return -1;
		}
	}
	uv = src + static_cast<size_t>(stride) * height;
	for (y = 0; y < height / 2; y++) {
		if (fwrite(uv + static_cast<size_t>(y) * stride, 1, width, fp) != width) {
			fclose(fp);
			return -1;
		}
	}
	fclose(fp);
	return 0;
}

static int wait_flip(struct display *display)
{
	while (display->req && !g_stop) {
		fd_set fds;
		FD_ZERO(&fds);
		FD_SET(display->fd, &fds);
		timeval tv{ 0, 200000 };
		const int ret = select(display->fd + 1, &fds, nullptr, nullptr, &tv);
		if (ret < 0) {
			if (errno == EINTR)
				continue;
			return -1;
		}
		if (ret == 0)
			continue;
		drmHandleEvent(display->fd, &display->drm_event_ctx);
		drmModeAtomicFree(display->req);
		display->req = nullptr;
	}
	return 0;
}

static Orientation flip_orientation(int hflip, int vflip)
{
	if (hflip && vflip)
		return Orientation::Rotate180;
	if (hflip)
		return Orientation::Rotate0Mirror;
	if (vflip)
		return Orientation::Rotate180Mirror;
	return Orientation::Rotate0;
}

struct Cam {
	unsigned csi = 0;
	unsigned lanes = 0;
	int video = -1;
	unsigned width = 0;
	unsigned height = 0;
	unsigned x = 0;
	unsigned y = 0;
	unsigned layer = 3;
	unsigned sw = 0;
	unsigned sh = 0;
	unsigned sf = 0;
	int hflip = 0;
	int vflip = 0;
	int ae = 1;
	int exp_us = 0;
	int again_milli = 0;
	unsigned buffers = 4;
	std::string subdev;
	std::string sensor;
	std::string entity;
};

class Preview {
public:
	Preview(struct display_buffer *buffer, unsigned csi, unsigned width, unsigned height,
		unsigned stride)
		: buffer_(buffer), csi_(csi), width_(width), height_(height), stride_(stride)
	{
	}

	void onRequest(Request *request)
	{
		if (request->status() == Request::RequestComplete)
			show(request);
		if (g_stop)
			return;
		request->reuse(Request::ReuseBuffers);
		if (camera_)
			camera_->queueRequest(request);
	}

	Camera *camera_ = nullptr;
	std::map<int, MappedFd> mapped_;
	std::atomic<unsigned> copied{ 0 };

	bool take()
	{
		std::lock_guard<std::mutex> lock(mutex_);
		if (!dirty_)
			return false;
		dirty_ = false;
		return true;
	}

	void request_dump()
	{
		dump_.store(1);
	}

private:
	void show(Request *request)
	{
		FrameBuffer *fb = request->buffers().begin()->second;
		const auto planes = fb->planes();
		const uint8_t *y;
		const uint8_t *uv;
		unsigned y_stride = stride_;
		unsigned uv_stride = stride_;

		if (planes.empty())
			return;
		y = static_cast<const uint8_t *>(plane_address(mapped_, planes[0]));
		if (!y)
			return;
		if (planes.size() >= 2) {
			uv = static_cast<const uint8_t *>(plane_address(mapped_, planes[1]));
			if (!uv)
				return;
		} else {
			uv = y + static_cast<size_t>(y_stride) * height_;
		}

		std::lock_guard<std::mutex> lock(mutex_);
		copy_nv12(static_cast<uint8_t *>(buffer_->map), buffer_->stride,
			  y, y_stride, uv, uv_stride, width_, height_);
		dirty_ = true;
		copied.fetch_add(1, std::memory_order_relaxed);
		if (dump_.exchange(0)) {
			char path[160];

			snprintf(path, sizeof(path), "demo_csi%u_%ux%u_%04u.nv12",
				 csi_, width_, height_, dumped_);
			if (write_nv12(path, static_cast<uint8_t *>(buffer_->map),
				       buffer_->stride, width_, height_) == 0) {
				fprintf(stderr, "dump %s %u 字节\n", path,
					width_ * height_ * 3 / 2);
				dumped_++;
			} else {
				fprintf(stderr, "写 %s 失败: %s\n", path, strerror(errno));
			}
		}
	}

	struct display_buffer *buffer_;
	unsigned csi_;
	unsigned width_;
	unsigned height_;
	unsigned stride_;
	std::mutex mutex_;
	bool dirty_ = false;
	std::atomic<int> dump_{ 0 };
	unsigned dumped_ = 0;
};

struct Running {
	Cam cam;
	std::shared_ptr<Camera> camera;
	std::unique_ptr<CameraConfiguration> config;
	std::unique_ptr<FrameBufferAllocator> allocator;
	std::vector<std::unique_ptr<Request>> requests;
	std::unique_ptr<Preview> preview;
	struct display_plane *plane = nullptr;
	struct display_buffer *buffer = nullptr;
	bool started = false;
};

static void apply_controls(Request *request, const Cam &cam)
{
	ControlList &controls = request->controls();

	if (cam.ae) {
		controls.set(controls::AeEnable, true);
		return;
	}
	controls.set(controls::AeEnable, false);
	if (cam.exp_us > 0)
		controls.set(controls::ExposureTime, static_cast<int32_t>(cam.exp_us));
	if (cam.again_milli > 0)
		controls.set(controls::AnalogueGain, cam.again_milli / 1000.0f);
}

extern "C" int demo_run_libcamera(int argc, char **argv, const struct demo_args_spec *spec)
{
	struct demo_args args;
	struct demo_board board;
	int chosen[DEMO_MAX_CAM];
	char err[512];
	struct display *display;
	std::vector<Cam> cams;
	struct sigaction action {};
	unsigned i;

	if (demo_args_parse(argc, argv, spec, &args) < 0)
		return 1;
	if (demo_board_scan(&board) < 0)
		return 1;
	demo_board_print(&board);
	if (demo_pick_ports(board.port, board.nport, &args, chosen, err, sizeof(err)) < 0)
		return 1;

	for (i = 0; i < (unsigned)args.cameras; i++) {
		const struct demo_port *port = &board.port[chosen[i]];
		struct demo_cam *src = &args.cam[i];
		Cam cam;

		if (!src->sensor_set) {
			if (demo_sensor_first_mode(port->subdev, (unsigned)args.lane,
						   &src->sw, &src->sh, &src->sf) < 0)
				return 1;
			src->sensor_set = 1;
			fprintf(stderr, "lane %d 第 %u 路默认模式 %ux%u@%u\n",
				args.lane, i + 1, src->sw, src->sh, src->sf);
		}
		if (demo_sensor_resolve_mode(port->subdev,
					     (args.lane == 4 && i > 0) ? 2u : (unsigned)args.lane,
					     &src->sw, &src->sh, &src->sf) < 0)
			return 1;
		fprintf(stderr, "使用 csi%u %s /dev/video%d\n", port->csi, port->sensor, port->mp);
		cam.csi = port->csi;
		cam.lanes = (args.lane == 4 && i > 0) ? 2u : (unsigned)args.lane;
		cam.video = port->mp;
		cam.width = src->w;
		cam.height = src->h;
		cam.x = src->x;
		cam.y = src->y;
		cam.layer = (unsigned)src->layer;
		cam.sw = src->sw;
		cam.sh = src->sh;
		cam.sf = src->sf;
		cam.hflip = src->hflip;
		cam.vflip = src->vflip;
		cam.ae = src->ae;
		cam.exp_us = src->exp_us;
		cam.again_milli = src->again_milli;
		cam.buffers = (unsigned)args.buffers;
		cam.subdev = port->subdev;
		cam.sensor = port->sensor;
		cams.push_back(cam);
	}

	display = display_init(0);
	if (!display) {
		fprintf(stderr, "display_init 失败\n");
		return 1;
	}
	fprintf(stderr, "屏幕 %ux%u\n", display->width, display->height);
	{
		unsigned auto_w = align_down(display->width / (unsigned)cams.size(), 16);
		unsigned auto_h = align_down(display->height, 8);
		unsigned cursor = 0;

		for (Cam &cam : cams) {
			if (!cam.width || !cam.height) {
				cam.width = auto_w;
				cam.height = auto_h;
			} else {
				cam.width = align_down(cam.width, 16);
				cam.height = align_down(cam.height, 8);
			}
			if (!cam.width || !cam.height) {
				fprintf(stderr, "输出尺寸对齐后是 0\n");
				display_exit(display);
				return 1;
			}
			if (!args.cam[&cam - &cams[0]].x_set)
				cam.x = cursor;
			cursor = cam.x + cam.width;
		}
	}

	action.sa_handler = on_signal;
	sigaction(SIGINT, &action, nullptr);
	sigaction(SIGTERM, &action, nullptr);

	CameraManager manager;
	if (manager.start() < 0) {
		fprintf(stderr, "CameraManager 启动失败\n");
		display_exit(display);
		return 1;
	}

	std::vector<Running> running;
	auto release = [&]() {
		g_stop = 1;
		for (Running &slot : running) {
			if (slot.started && slot.camera)
				slot.camera->stop();
			slot.started = false;
			slot.requests.clear();
			slot.allocator.reset();
			slot.preview.reset();
			if (slot.camera) {
				slot.camera->release();
				slot.camera.reset();
			}
			if (slot.buffer)
				display_free_buffer(slot.buffer);
			if (slot.plane)
				display_free_plane(slot.plane);
			slot.buffer = nullptr;
			slot.plane = nullptr;
		}
		manager.stop();
		display_exit(display);
	};

	for (const Cam &cam : cams) {
		Running slot;
		StreamConfiguration *cfg;
		Stream *stream;

		slot.cam = cam;
		if (!read_first_line("/sys/class/video4linux/video" + std::to_string(cam.video) + "/name",
				     &slot.cam.entity) ||
		    slot.cam.entity.rfind("vvcam-video.", 0) != 0) {
			fprintf(stderr, "/dev/video%d 不是 vvcam 采集节点\n", cam.video);
			release();
			return 1;
		}
		slot.camera = manager.get(slot.cam.entity);
		if (!slot.camera || slot.camera->acquire() < 0) {
			fprintf(stderr, "打开 %s 失败\n", slot.cam.entity.c_str());
			release();
			return 1;
		}
		slot.config = slot.camera->generateConfiguration({ StreamRole::Viewfinder });
		if (!slot.config || slot.config->empty()) {
			fprintf(stderr, "%s 没有可用的流配置\n", slot.cam.entity.c_str());
			release();
			return 1;
		}
		cfg = &slot.config->at(0);
		cfg->pixelFormat = formats::NV12;
		cfg->size = Size(cam.width, cam.height);
		cfg->bufferCount = cam.buffers ? cam.buffers : 4;
		slot.config->orientation = flip_orientation(cam.hflip, cam.vflip);
		{
			SensorConfiguration sensor;

			sensor.outputSize = Size(cam.sw, cam.sh);
			sensor.bitDepth = cam.sf;
			slot.config->sensorConfig = sensor;
		}
		if (slot.config->validate() == CameraConfiguration::Invalid) {
			fprintf(stderr, "%s 配置无效\n", slot.cam.entity.c_str());
			release();
			return 1;
		}
		if (cfg->size.width != cam.width || cfg->size.height != cam.height) {
			fprintf(stderr, "/dev/video%d 配置回读 %ux%u，请求 %ux%u\n",
				cam.video, cfg->size.width, cfg->size.height, cam.width, cam.height);
			slot.cam.width = cfg->size.width;
			slot.cam.height = cfg->size.height;
		}
		cfg->bufferCount = slot.cam.buffers ? slot.cam.buffers : 4;
		slot.plane = demo_video_plane(display, DRM_FORMAT_NV12, slot.cam.layer);
		if (!slot.plane) {
			release();
			return 1;
		}
		slot.buffer = display_allocate_buffer(slot.plane, slot.cam.width, slot.cam.height);
		if (!slot.buffer || !slot.buffer->map) {
			fprintf(stderr, "分配显示 buffer 失败\n");
			release();
			return 1;
		}
		if (slot.camera->configure(slot.config.get()) < 0) {
			fprintf(stderr, "%s configure 失败\n", slot.cam.entity.c_str());
			release();
			return 1;
		}
		stream = cfg->stream();
		slot.allocator = std::make_unique<FrameBufferAllocator>(slot.camera);
		if (slot.allocator->allocate(stream) < 0) {
			fprintf(stderr, "分配采集 buffer 失败\n");
			release();
			return 1;
		}
		slot.preview = std::make_unique<Preview>(slot.buffer, slot.cam.csi,
							 slot.cam.width, slot.cam.height,
							 cfg->stride ? cfg->stride : slot.cam.width);
		slot.preview->camera_ = slot.camera.get();
		slot.camera->requestCompleted.connect(slot.preview.get(), &Preview::onRequest);
		for (const std::unique_ptr<FrameBuffer> &fb : slot.allocator->buffers(stream)) {
			std::unique_ptr<Request> request = slot.camera->createRequest();
			if (!request || request->addBuffer(stream, fb.get()) < 0) {
				fprintf(stderr, "创建 request 失败\n");
				release();
				return 1;
			}
			apply_controls(request.get(), slot.cam);
			slot.requests.push_back(std::move(request));
		}
		fprintf(stderr, "预览 csi%u /dev/video%d %ux%u +%u+%u layer %u\n",
			slot.cam.csi, slot.cam.video, slot.cam.width, slot.cam.height,
			slot.cam.x, slot.cam.y, slot.cam.layer);
		running.push_back(std::move(slot));
	}

	sleep(1);
	for (Running &slot : running) {
		const int ret = slot.camera->start();
		if (ret < 0) {
			fprintf(stderr, "csi%u %s 开流失败: %s\n",
				slot.cam.csi, slot.cam.sensor.c_str(), strerror(-ret));
			release();
			return 1;
		}
		slot.started = true;
	}
	for (Running &slot : running) {
		for (std::unique_ptr<Request> &request : slot.requests) {
			if (slot.camera->queueRequest(request.get()) < 0) {
				fprintf(stderr, "csi%u %s 开流失败: %s\n",
					slot.cam.csi, slot.cam.sensor.c_str(), "queueRequest");
				release();
				return 1;
			}
		}
	}

	StdinKeys keys;
	keys.enable();
	bool checked = false;
	struct timeval tv;
	unsigned shown = 0;
	gettimeofday(&tv, nullptr);

	while (!g_stop) {
		const int key = keys.poll();
		bool dirty = false;
		bool modeset = false;
		bool commit_ok = true;
		struct timeval now;

		if (key == 'q')
			break;
		if (key == 'd' && !running.empty())
			running[0].preview->request_dump();
		for (Running &slot : running) {
			if (slot.preview->take())
				dirty = true;
		}
		if (!checked) {
			bool saw = false;
			for (const Running &slot : running) {
				if (slot.preview->copied.load(std::memory_order_relaxed) > 0)
					saw = true;
			}
			if (saw) {
				checked = true;
				for (const Running &slot : running) {
					if (demo_sensor_check_mode(slot.cam.subdev.c_str(),
								   slot.cam.sw, slot.cam.sh,
								   slot.cam.sf, slot.cam.lanes) < 0) {
						fprintf(stderr, "csi%u %s 停流\n",
							slot.cam.csi, slot.cam.sensor.c_str());
						release();
						return 1;
					}
				}
			}
		}
		if (!dirty) {
			usleep(5000);
			continue;
		}
		for (Running &slot : running) {
			if (modeset)
				slot.plane->first = false;
			if (display_update_buffer(slot.buffer, slot.cam.x, slot.cam.y) != 0) {
				commit_ok = false;
				break;
			}
			modeset = true;
		}
		if (!commit_ok || display_commit(display) != 0) {
			fprintf(stderr, "送显失败\n");
			break;
		}
		shown++;
		gettimeofday(&now, nullptr);
		if ((now.tv_sec - tv.tv_sec) * 1000000LL + (now.tv_usec - tv.tv_usec) >= 1000000) {
			fprintf(stderr, "display %u  ", shown);
			for (unsigned n = 0; n < running.size(); n++)
				fprintf(stderr, "[%u] %u  ", n,
					running[n].preview->copied.load(std::memory_order_relaxed));
			fprintf(stderr, "\n");
			shown = 0;
			for (Running &slot : running)
				slot.preview->copied.store(0, std::memory_order_relaxed);
			tv = now;
		}
		if (wait_flip(display) < 0) {
			fprintf(stderr, "等待 vsync 失败\n");
			break;
		}
	}

	const bool saw = checked;
	release();
	return saw ? 0 : 1;
}
