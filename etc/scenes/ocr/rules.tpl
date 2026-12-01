# aicam.rules/1 —— OCR 字符核对（场景脚手架，生成后请逐行填 <待填>）

standard <待填：客户标准全名与编号>

# 4.1.1：cosine（一处用余弦看方向是否一致，一处用 L2 看绝对偏移是否超限）
R-4-1-1-a  cosine <待填阈值>  clip_tiny_template.aicw  4.1.1   # <待填：确认度量与阈值>
# 4.1.2：l2（一处用余弦看方向是否一致，一处用 L2 看绝对偏移是否超限）
R-4-1-2-b  l2 <待填阈值>  clip_tiny_template.aicw  4.1.2   # <待填：确认度量与阈值>
