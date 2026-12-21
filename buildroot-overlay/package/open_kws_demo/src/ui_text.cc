/* Copyright (c) 2026, Canaan Bright Sight Co., Ltd
 * SPDX-License-Identifier: BSD-3-Clause
 */
#include "ui_text.h"

#include <map>

namespace {

const UiText kZh = {
    "开放词汇唤醒  Open-KWS",
    "唤醒得分（得分 − 阈值，红线为触发线）",
    "音量",
    "已注册 %d / %d 个唤醒词",
    "还没有唤醒词\n点击「注册新词」开始",
    "注册新词", "取消注册",
    "录第%d段", "录音中…", "录音",
    "开始检测", "停止检测",
    "清空全部", "确认清空?",
    "删除", "确认删除",
    "  含验证", "%s   阈值 %.2f%s",
    "唤醒！%s",
    "已加载 %d 个唤醒词%s，点击「开始检测」",
    "（%d 个文件无效）",
    "点击「注册新词」开始注册",
    "已切换到中文唤醒词",
    "注册 %s：点击「录第1段」，然后说出唤醒词（4 字以上）",
    "最多注册 %d 个唤醒词，请先删除",
    "请说出唤醒词…（说完会自动结束）",
    "正在录音…",
    "第%d段 OK（%.2fs, SNR %.1fdB）。请录第%d段",
    "第%d段已收下（%.2fs, SNR %.1fdB，环境偏吵，唤醒率可能偏低）。请录第%d段",
    "第%d段不合格：%s（%.2fs，峰值 %.2f，削波 %.1f%%，SNR %.1fdB），请重录",
    "第%d段几乎听不到人声（只比底噪高 %.1f dB，至少要 %.0f dB），请靠近麦克风、说话大声一些",
    "第%d段：没有检测到说话声，请靠近麦克风、说话大声一些",
    "正在计算唤醒词模型…",
    "正在计算唤醒词模型… %d/%d",
    "正在检查与已注册唤醒词的相似度…",
    "正在检查与已注册唤醒词的相似度… %d/%d",
    "%s 注册成功！%s   阈值 %.3f，共 %d 个唤醒词",
    "注册失败：%s",
    "注册失败：与已注册的 %s 太相似（%.2f），请换一个词",
    "注册失败：说 %s 时也会唤醒新词（%.2f），请换一个词",
    "已取消注册",
    "检测中（%d 个唤醒词）… 请说出任一唤醒词",
    "检测已停止",
    "唤醒 %s：%s  score=%.3f（阈值 %.3f%s）",
    "，最弱音节 %.2f",
    "已删除 %s（%d 个文件），剩余 %d 个唤醒词",
    "再次点击「确认删除」删除 %s",
    "再次点击「确认清空?」删除全部唤醒词和录音",
    "已清空全部唤醒词（删除 %d 个文件）",
    "已取消删除", "已取消清空",
    "灵敏度：%s",
    "每块 %.1f ms（前端 %.1f / KPU %.1f / 打分 %.1f）· 验证拦截 %d",
    "检测出错，已停止：%s",
    "注册出错，已取消：%s",
};

const UiText kEn = {
    "Open-KWS  English",
    "Wake score (score - threshold; red line = trigger)",
    "Level",
    "Keywords  %d / %d",
    "No wake words yet\nTap \"New word\" to start",
    "New word", "Cancel",
    "Record take %d", "Recording...", "Record",
    "Start detect", "Stop detect",
    "Clear all", "Confirm clear?",
    "Delete", "Confirm",
    "  verify", "%s   th %.2f%s",
    "WAKE  %s",
    "Loaded %d wake word(s)%s. Tap \"Start detect\"",
    " (%d file(s) invalid)",
    "Tap \"New word\" to register an English wake word",
    "Switched to English wake words",
    "Enrolling %s: tap \"Record take 1\", then say the wake word "
    "(3+ syllables, e.g. \"Hey Kendryte\")",
    "At most %d wake words; delete one first",
    "Say the wake word... (recording stops by itself)",
    "Recording...",
    "Take %d OK (%.2fs, SNR %.1fdB). Now record take %d",
    "Take %d kept (%.2fs, SNR %.1fdB -- noisy, wake-up may "
    "be less reliable). Now record take %d",
    "Take %d rejected: %s (%.2fs, peak %.2f, clip %.1f%%, SNR %.1fdB)",
    "Take %d has almost no speech in it (only %.1f dB above the noise "
    "floor, %.0f dB needed). Move closer and speak up",
    "Take %d: no speech detected, speak louder or move closer",
    "Building the wake word model...",
    "Building the wake word model... %d/%d",
    "Checking similarity with the existing wake words...",
    "Checking similarity with the existing wake words... %d/%d",
    "%s enrolled: %s   (threshold %.3f, %d word(s) total)",
    "Enrollment failed: %s",
    "Enrollment failed: too similar to %s (%.2f), pick another word",
    "Enrollment failed: saying %s would also wake the new word "
    "(%.2f), pick another word",
    "Enrollment cancelled",
    "Listening (%d wake word(s))... say any of them",
    "Detection stopped",
    "Woke on %s: %s  score %.3f (th %.3f%s)",
    ", weakest syllable %.2f",
    "Deleted %s (%d file(s)); %d wake word(s) left",
    "Tap \"Confirm\" again to delete %s",
    "Tap \"Confirm clear?\" again to delete every wake word",
    "Cleared all wake words (%d file(s) removed)",
    "Delete cancelled", "Clear cancelled",
    "Sensitivity: %s",
    "%.1f ms per chunk (frontend %.1f / KPU %.1f / decode %.1f) - %d vetoed",
    "Detection error, stopped: %s",
    "Enrollment error, cancelled: %s",
};

using Table = std::map<std::string, const char *>;

const Table kReasonZh = {
    {"too short", "录音太短，请说完整的唤醒词"},
    {"too long", "录音太长，请只说唤醒词"},
    {"too quiet", "音量过低，请靠近麦克风"},
    {"clipped", "音量过大（削波），请离远一点或小声一些"},
    {"too noisy", "几乎听不到人声，请靠近麦克风"},
    {"no speech", "没有检测到说话声，请靠近麦克风、说话大声一些"},
    {"model error", "模型推理出错，请重试"},
};

const Table kReasonEn = {
    {"too short", "recording too short, say the whole wake word"},
    {"too long", "recording too long, say only the wake word"},
    {"too quiet", "too quiet, move closer to the microphone"},
    {"clipped", "too loud (clipping), move back or speak more softly"},
    {"too noisy", "almost no speech, move closer to the mic"},
    {"no speech", "no speech detected, speak louder or move closer"},
    {"model error", "model inference failed, please try again"},
};

const Table kErrorZh = {
    {"need at least 2 recordings", "至少需要 2 段录音"},
    {"no unit sequence decoded", "未能识别出声韵母，请重录"},
    {"no phoneme sequence decoded", "未能识别出音素，请重录"},
    {"keyword too short", "唤醒词太短，请换一个 4 字以上的词"},
    {"wake word too short", "唤醒词太短，请换一个更长的词"},
    {"recordings inconsistent", "几段录音差异太大，请保持一致重录"},
    {"model error", "模型推理出错，请重试"},
};

const Table kErrorEn = {
    {"need at least 2 recordings", "at least 2 takes are needed"},
    {"no unit sequence decoded", "could not decode any units, record again"},
    {"no phoneme sequence decoded", "could not decode any phonemes, record again"},
    {"keyword too short", "wake word too short, pick a longer one"},
    {"wake word too short", "wake word too short: 3+ syllables and 6+ phonemes, "
                            "e.g. \"Hey Kendryte\""},
    {"recordings inconsistent", "the takes differ too much, say it the same way"},
    {"model error", "model inference failed, please try again"},
};

std::string lookup(const Table &t, const std::string &key)
{
    auto it = t.find(key);
    return it == t.end() ? key : it->second;
}

} // namespace

const UiText &ui_text(kws::Lang lang)
{
    return lang == kws::Lang::ZH ? kZh : kEn;
}

std::string ui_reason(kws::Lang lang, const std::string &reason)
{
    return lookup(lang == kws::Lang::ZH ? kReasonZh : kReasonEn, reason);
}

std::string ui_error(kws::Lang lang, const std::string &error)
{
    return lookup(lang == kws::Lang::ZH ? kErrorZh : kErrorEn, error);
}
