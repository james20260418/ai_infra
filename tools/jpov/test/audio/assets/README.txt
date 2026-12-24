JPOVAudio 测试素材（2026-12-24）
来源：freesound.org（Openverse 检索），CC0 / CC-BY；已统一转 48 kHz WAV PCM16。

- wind_loop_15s.wav   —— 广阔平原风声（15 s 无缝循环；从 181 s 循环版截取并首尾交叉淡化）
                        来源 https://freesound.org/s/167684  (CC0)
- wave_crash_beach.wav —— 海浪击岸一次（4.42 s stereo）
                        来源 https://freesound.org/s/628028  (CC-BY)
- seagull_call.wav    —— 海鸥叫声（6.20 s stereo，原 11k 升采样）
                        来源 https://freesound.org/s/166707  (CC0)
- musket_shot.wav     —— 滑膛枪开枪（1.79 s mono，已掐掉 0.61 s 头部静音）
                        来源 https://freesound.org/s/234869  (CC0)

gold（audio_scene_gold_test 用，裸 float32 / 48k stereo / 前 6 秒；由 scene_gold_gen 重新生成）：
- scene1_gold_6s.f32 + .json  （RenderWavesSeagull）
- scene2_gold_6s.f32 + .json  （RenderMusketVolley）
