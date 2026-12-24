/*
 * SPDX-License-Identifier: Apache-2.0
 */

#include "config.h"

#include <cerrno>
#include <cstdarg>
#include <cstdio>
#include <cstdlib>
#include <cstring>

#include <dirent.h>
#include <fcntl.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <unistd.h>

#include <cJSON.h>

namespace
{

/* Where to look for kmodels, one level down. Every AI demo in the tree
 * installs into a directory of its own under here. */
const char *const kModelRoot = "/root/app";

bool file_readable(const std::string &path)
{
	return !path.empty() && access(path.c_str(), R_OK) == 0;
}

void add_error(std::vector<std::string> *errors, const char *fmt, ...)
	__attribute__((format(printf, 2, 3)));

void add_error(std::vector<std::string> *errors, const char *fmt, ...)
{
	char buf[256];
	va_list ap;

	if (errors == nullptr)
		return;

	va_start(ap, fmt);
	vsnprintf(buf, sizeof(buf), fmt, ap);
	va_end(ap);
	errors->push_back(buf);
}

/* cJSON getters that leave the default alone when the field is missing or of
 * the wrong type. A document the browser built by hand is allowed to be
 * short; what it does say has to make sense. */

std::string get_str(const cJSON *o, const char *name, const std::string &def)
{
	const cJSON *v = cJSON_GetObjectItemCaseSensitive(o, name);

	if (!cJSON_IsString(v) || v->valuestring == nullptr)
		return def;
	return v->valuestring;
}

double get_num(const cJSON *o, const char *name, double def)
{
	const cJSON *v = cJSON_GetObjectItemCaseSensitive(o, name);

	if (!cJSON_IsNumber(v))
		return def;
	return v->valuedouble;
}

bool get_bool(const cJSON *o, const char *name, bool def)
{
	const cJSON *v = cJSON_GetObjectItemCaseSensitive(o, name);

	if (cJSON_IsBool(v))
		return cJSON_IsTrue(v) ? true : false;
	return def;
}

/* Enough JSON string escaping for a path or a name: quotes, backslashes and
 * control characters. Everything else, UTF-8 included, goes through as it is.
 */
std::string esc(const std::string &in)
{
	std::string out;

	out.reserve(in.size() + 16);
	for (unsigned char c : in) {
		switch (c) {
		case '"':  out += "\\\""; break;
		case '\\': out += "\\\\"; break;
		case '\n': out += "\\n"; break;
		case '\r': out += "\\r"; break;
		case '\t': out += "\\t"; break;
		default:
			if (c < 0x20) {
				char b[8];

				snprintf(b, sizeof(b), "\\u%04x", c);
				out += b;
			} else {
				out += (char)c;
			}
		}
	}
	return out;
}

std::string num(double v, int digits)
{
	char b[32];

	snprintf(b, sizeof(b), "%.*f", digits, v);
	return b;
}

bool known_task(const std::string &t)
{
	return t.empty() || t == "face" || t == "plate" || t == "vehicle" ||
	       t == "object" || t == "person";
}

void parse_channel(const cJSON *c, ChanCfg *out)
{
	const cJSON *classes;

	out->name = get_str(c, "name", "");
	out->url = get_str(c, "url", "");
	out->enabled = get_bool(c, "enabled", true);
	out->task = get_str(c, "task", "");
	out->model = get_str(c, "model", "");
	out->reco = get_str(c, "reco", "");
	out->thresh = (float)get_num(c, "thresh", 0.6);
	out->nms = (float)get_num(c, "nms", 0.2);

	classes = cJSON_GetObjectItemCaseSensitive(c, "classes");
	if (cJSON_IsArray(classes)) {
		const cJSON *one;

		cJSON_ArrayForEach(one, classes)
			if (cJSON_IsNumber(one))
				out->classes.push_back((int)one->valuedouble);
	}
}

bool parse_root(const cJSON *root, BoxCfg *out, std::vector<std::string> *errors)
{
	const cJSON *o;
	const cJSON *channels;

	if (!cJSON_IsObject(root)) {
		add_error(errors, "配置不是一个 JSON 对象");
		return false;
	}

	o = cJSON_GetObjectItemCaseSensitive(root, "layout");
	if (cJSON_IsObject(o)) {
		const std::string mode = get_str(o, "mode", "auto");

		if (mode == "auto") {
			out->rows = 0;
			out->cols = 0;
		} else {
			out->rows = (unsigned)get_num(o, "rows", 0);
			out->cols = (unsigned)get_num(o, "cols", 0);
		}
	}

	out->fill = get_num(root, "fill", out->fill);
	out->boxes = get_bool(root, "boxes", out->boxes);

	{
		const std::string u = get_str(root, "osd_url", "");

		if (u == "off")
			out->osd_url = OsdUrlOff;
		else if (u == "idle")
			out->osd_url = OsdUrlIdle;
		else if (u == "always")
			out->osd_url = OsdUrlAlways;
		else if (!u.empty()) {
			add_error(errors,
				  "osd_url 只能是 always、idle 或 off");
			return false;
		}
	}
	out->osd_qr = get_bool(root, "osd_qr", out->osd_qr);

	out->ai_debug = get_bool(root, "ai_debug", out->ai_debug);
	out->dec_extra = (unsigned)get_num(root, "dec_extra", out->dec_extra);
	out->ai_font = get_str(root, "ai_font", out->ai_font);

	o = cJSON_GetObjectItemCaseSensitive(root, "ai");
	if (cJSON_IsObject(o)) {
		out->ai_w = (unsigned)get_num(o, "width", out->ai_w);
		out->ai_h = (unsigned)get_num(o, "height", out->ai_h);
	}

	o = cJSON_GetObjectItemCaseSensitive(root, "file");
	if (cJSON_IsObject(o)) {
		out->file.rate = get_num(o, "rate", out->file.rate);
		out->file.loop = get_bool(o, "loop", out->file.loop);
	}

	o = cJSON_GetObjectItemCaseSensitive(root, "web");
	if (cJSON_IsObject(o))
		out->web_port = (int)get_num(o, "port", out->web_port);

	channels = cJSON_GetObjectItemCaseSensitive(root, "channels");
	if (channels != nullptr && !cJSON_IsArray(channels)) {
		add_error(errors, "channels 必须是数组");
		return false;
	}
	if (cJSON_IsArray(channels)) {
		const cJSON *c;

		cJSON_ArrayForEach(c, channels) {
			ChanCfg one;

			if (!cJSON_IsObject(c)) {
				add_error(errors, "channels 里有一项不是对象");
				return false;
			}
			parse_channel(c, &one);
			out->channels.push_back(one);
		}
	}

	return true;
}

} /* namespace */

/* --------------------------------------------------------------------- */

unsigned BoxCfg::live_channels() const
{
	unsigned n = 0;

	for (size_t i = 0; i < channels.size(); i++)
		if (channels[i].enabled)
			n++;
	return n;
}

bool config_validate(const BoxCfg &cfg, std::vector<std::string> *errors)
{
	const size_t before = errors != nullptr ? errors->size() : 0;

	if (cfg.live_channels() > kMaxChannels)
		add_error(errors,
			  "启用了 %u 路，最多 %u 路（一路占一个显示图层）",
			  cfg.live_channels(), kMaxChannels);

	if (cfg.fill < 0.0 || cfg.fill > 1.0)
		add_error(errors, "填充比例要在 0 和 1 之间，现在是 %.2f",
			  cfg.fill);

	if (cfg.rows != 0 || cfg.cols != 0) {
		if (cfg.rows < 1 || cfg.cols < 1 || cfg.rows > 6 || cfg.cols > 6)
			add_error(errors, "分屏行列要在 1 到 6 之间");
		else if (cfg.rows * cfg.cols < cfg.live_channels())
			add_error(errors,
				  "%ux%u 的分屏只有 %u 格，装不下 %u 路",
				  cfg.rows, cfg.cols, cfg.rows * cfg.cols,
				  cfg.live_channels());
	}

	/*
	 * A tensor is a plain {1,3,h,w} block, so the three planes have to sit
	 * back to back with no padding - which happens only when the width is
	 * a multiple of the scale engine's 16 sample stride. Caught here so
	 * that the page can say so, rather than in attach_ai() where only the
	 * console would ever see it.
	 */
	if (cfg.ai_w < 16 || cfg.ai_h < 16 || (cfg.ai_w % 16) != 0 ||
	    (cfg.ai_h & 1))
		add_error(errors,
			  "推理尺寸 %ux%u 不合法：宽要是 16 的倍数，高要是偶数",
			  cfg.ai_w, cfg.ai_h);

	if (cfg.web_port < 1 || cfg.web_port > 65535)
		add_error(errors, "网页端口 %d 不合法", cfg.web_port);

	/* 0 means "as fast as the hardware goes", which is a real setting, so
	 * only negatives are refused. */
	if (cfg.file.rate < 0.0)
		add_error(errors, "文件速率不能是负数，现在是 %.2f",
			  cfg.file.rate);

	for (size_t i = 0; i < cfg.channels.size(); i++) {
		const ChanCfg &c = cfg.channels[i];
		const char *who = c.name.empty() ? "" : c.name.c_str();
		char tag[64];

		if (who[0])
			snprintf(tag, sizeof(tag), "通道 %zu（%s）", i, who);
		else
			snprintf(tag, sizeof(tag), "通道 %zu", i);

		if (c.url.empty()) {
			add_error(errors, "%s：地址是空的", tag);
			continue;
		}
		if (!known_task(c.task)) {
			add_error(errors, "%s：没有叫 '%s' 的算法", tag,
				  c.task.c_str());
			continue;
		}

		/* Checked whichever algorithm is selected, including none: the
		 * page keeps the number on the row, so a bad one typed today
		 * would go live the moment somebody picks an algorithm. */
		if (c.thresh < 0.0f || c.thresh > 1.0f)
			add_error(errors, "%s：门限要在 0 和 1 之间", tag);
		if (c.nms < 0.0f || c.nms > 1.0f)
			add_error(errors, "%s：NMS 要在 0 和 1 之间", tag);

		for (size_t k = 0; k < c.classes.size(); k++)
			if (c.classes[k] < 0 || c.classes[k] > 79) {
				add_error(errors, "%s：类别号 %d 超出 0~79", tag,
					  c.classes[k]);
				break;
			}

		/* Only what is going to run is checked for its model: a channel
		 * that is switched off may name a model that is not installed
		 * yet, and saying so would be noise. */
		if (!c.enabled || c.task.empty())
			continue;

		if (c.model.empty())
			add_error(errors, "%s：选了算法但没有模型文件", tag);
		else if (!file_readable(c.model))
			add_error(errors, "%s：模型 %s 读不到", tag,
				  c.model.c_str());

		if (c.task == "plate" && !c.reco.empty() &&
		    !file_readable(c.reco))
			add_error(errors, "%s：车牌识别模型 %s 读不到", tag,
				  c.reco.c_str());
	}

	return errors == nullptr || errors->size() == before;
}

bool config_parse(const char *json, int len, BoxCfg *out,
		  std::vector<std::string> *errors)
{
	cJSON *root;
	BoxCfg cfg;

	if (json == nullptr || len <= 0) {
		add_error(errors, "没有收到配置内容");
		return false;
	}

	root = cJSON_ParseWithLength(json, (size_t)len);
	if (root == nullptr) {
		const char *at = cJSON_GetErrorPtr();

		add_error(errors, "JSON 解析失败%s%.32s",
			  at != nullptr ? "，出错位置附近：" : "",
			  at != nullptr ? at : "");
		return false;
	}

	if (!parse_root(root, &cfg, errors)) {
		cJSON_Delete(root);
		return false;
	}
	cJSON_Delete(root);

	if (!config_validate(cfg, errors))
		return false;

	*out = cfg;
	return true;
}

bool config_load(const char *path, BoxCfg *out, std::string *err)
{
	std::vector<std::string> errors;
	std::string text;
	char buf[4096];
	FILE *f;
	size_t n;

	f = fopen(path, "rb");
	if (f == nullptr) {
		/* Not there is the normal state of a box that has never been
		 * configured, and the whole point of this release. */
		if (errno == ENOENT)
			return true;
		if (err != nullptr)
			*err = std::string("打不开：") + strerror(errno);
		return false;
	}

	while ((n = fread(buf, 1, sizeof(buf), f)) > 0)
		text.append(buf, n);
	fclose(f);

	if (!config_parse(text.c_str(), (int)text.size(), out, &errors)) {
		if (err != nullptr) {
			*err = errors.empty() ? "内容不合法" : errors[0];
			for (size_t i = 1; i < errors.size(); i++)
				*err += "；" + errors[i];
		}
		return false;
	}
	return true;
}

std::string config_to_json(const BoxCfg &cfg)
{
	std::string out;

	out += "{\n";
	out += "  \"version\": 1,\n";
	out += "  \"layout\": { \"mode\": \"";
	out += (cfg.rows == 0 || cfg.cols == 0) ? "auto" : "fixed";
	out += "\", \"rows\": " + std::to_string(cfg.rows) +
	       ", \"cols\": " + std::to_string(cfg.cols) + " },\n";
	out += "  \"fill\": " + num(cfg.fill, 2) + ",\n";
	out += std::string("  \"boxes\": ") + (cfg.boxes ? "true" : "false") +
	       ",\n";
	out += std::string("  \"osd_url\": \"") +
	       (cfg.osd_url == OsdUrlOff	 ? "off" :
		cfg.osd_url == OsdUrlIdle	 ? "idle" :
						   "always") +
	       "\",\n";
	out += std::string("  \"osd_qr\": ") + (cfg.osd_qr ? "true" : "false") +
	       ",\n";
	out += "  \"ai\": { \"width\": " + std::to_string(cfg.ai_w) +
	       ", \"height\": " + std::to_string(cfg.ai_h) + " },\n";
	out += "  \"ai_font\": \"" + esc(cfg.ai_font) + "\",\n";
	out += std::string("  \"ai_debug\": ") +
	       (cfg.ai_debug ? "true" : "false") + ",\n";
	out += "  \"dec_extra\": " + std::to_string(cfg.dec_extra) + ",\n";
	out += "  \"file\": { \"rate\": " + num(cfg.file.rate, 2) +
	       ", \"loop\": " + (cfg.file.loop ? "true" : "false") + " },\n";
	out += "  \"web\": { \"port\": " + std::to_string(cfg.web_port) +
	       " },\n";
	out += "  \"channels\": [";

	for (size_t i = 0; i < cfg.channels.size(); i++) {
		const ChanCfg &c = cfg.channels[i];

		out += i ? ",\n" : "\n";
		out += "    {\n";
		out += "      \"name\": \"" + esc(c.name) + "\",\n";
		out += "      \"url\": \"" + esc(c.url) + "\",\n";
		out += std::string("      \"enabled\": ") +
		       (c.enabled ? "true" : "false") + ",\n";
		out += "      \"task\": \"" + esc(c.task) + "\",\n";
		out += "      \"model\": \"" + esc(c.model) + "\",\n";
		out += "      \"reco\": \"" + esc(c.reco) + "\",\n";
		out += "      \"thresh\": " + num(c.thresh, 2) + ",\n";
		out += "      \"nms\": " + num(c.nms, 2) + ",\n";
		out += "      \"classes\": [";
		for (size_t k = 0; k < c.classes.size(); k++) {
			if (k)
				out += ", ";
			out += std::to_string(c.classes[k]);
		}
		out += "]\n";
		out += "    }";
	}

	out += cfg.channels.empty() ? "]\n" : "\n  ]\n";
	out += "}\n";
	return out;
}

bool config_save(const char *path, const BoxCfg &cfg, std::string *err)
{
	const std::string text = config_to_json(cfg);
	std::string tmp = std::string(path) + ".tmp";
	int fd;

	/*
	 * Written beside the real file and renamed over it. A rename within
	 * one directory is atomic, so a box that loses power while saving
	 * comes back with either the old configuration or the new one, never
	 * with half a document that will not parse.
	 */
	fd = open(tmp.c_str(), O_WRONLY | O_CREAT | O_TRUNC, 0644);
	if (fd < 0) {
		if (err != nullptr)
			*err = std::string("写不了 ") + tmp + "：" +
			       strerror(errno);
		return false;
	}

	size_t off = 0;

	while (off < text.size()) {
		const ssize_t n = write(fd, text.data() + off,
					text.size() - off);

		if (n <= 0) {
			if (errno == EINTR)
				continue;
			if (err != nullptr)
				*err = std::string("写失败：") +
				       strerror(errno);
			close(fd);
			unlink(tmp.c_str());
			return false;
		}
		off += (size_t)n;
	}

	/* Before the rename, so that the name never points at a file whose
	 * contents have not reached the card yet. */
	fsync(fd);
	close(fd);

	if (rename(tmp.c_str(), path) != 0) {
		if (err != nullptr)
			*err = std::string("改名失败：") + strerror(errno);
		unlink(tmp.c_str());
		return false;
	}
	return true;
}

bool config_writable(const char *path)
{
	std::string tmp = std::string(path) + ".probe";
	int fd;

	/* The directory may not exist yet on a board that has never had the
	 * assets installed. */
	{
		const std::string p(path);
		const size_t slash = p.rfind('/');

		if (slash != std::string::npos && slash > 0)
			mkdir(p.substr(0, slash).c_str(), 0755);
	}

	fd = open(tmp.c_str(), O_WRONLY | O_CREAT | O_TRUNC, 0644);
	if (fd < 0)
		return false;
	close(fd);
	unlink(tmp.c_str());
	return true;
}

std::vector<std::string> config_scan_models()
{
	std::vector<std::string> out;
	DIR *root = opendir(kModelRoot);
	struct dirent *e;

	if (root == nullptr)
		return out;

	while ((e = readdir(root)) != nullptr) {
		std::string sub;
		DIR *d;
		struct dirent *f;

		if (e->d_name[0] == '.')
			continue;

		sub = std::string(kModelRoot) + "/" + e->d_name;
		d = opendir(sub.c_str());
		if (d == nullptr)
			continue;

		while ((f = readdir(d)) != nullptr) {
			const size_t len = strlen(f->d_name);

			if (len < 8 ||
			    strcmp(f->d_name + len - 7, ".kmodel") != 0)
				continue;
			out.push_back(sub + "/" + f->d_name);
		}
		closedir(d);
	}
	closedir(root);

	return out;
}
