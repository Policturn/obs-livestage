# The speaker marks and the bubble match the window header.
Add-Type -AssemblyName System.Drawing
$images = foreach ($s in @(16,24,32,48,64,128,256)) {
    $bmp = [System.Drawing.Bitmap]::new($s, $s)
    $g = [System.Drawing.Graphics]::FromImage($bmp)
    $g.SmoothingMode = 'AntiAlias'
    $g.ScaleTransform(($s/64.0), ($s/64.0))
    $shape = [System.Drawing.Drawing2D.GraphicsPath]::new()
    $shape.AddArc(2, 2, 26, 26, 180, 90)
    $shape.AddArc(36, 2, 26, 26, 270, 90)
    $shape.AddArc(36, 30, 26, 26, 0, 90)
    $shape.AddLine(28, 56, 16, 63)
    $shape.AddLine(16, 63, 16, 56)
    $shape.AddArc(2, 30, 26, 26, 90, 90)
    $shape.CloseFigure()
    $blue = [System.Drawing.SolidBrush]::new([System.Drawing.Color]::FromArgb(47, 115, 242))
    $g.FillPath($blue, $shape)
    $pen = [System.Drawing.Pen]::new([System.Drawing.Color]::White, 5)
    $pen.StartCap = $pen.EndCap = 'Round'
    $heights = @(4, 11, 16, 9, 4)
    for($i=0;$i -lt 5;$i++) {
        $g.DrawLine($pen, (14+9*$i), (29-$heights[$i]), (14+9*$i), (29+$heights[$i]))
    }
    $ms = [System.IO.MemoryStream]::new()
    $bmp.Save($ms, [System.Drawing.Imaging.ImageFormat]::Png)
    [pscustomobject]@{ size=($s%256); data=$ms.ToArray() }
    $ms.Dispose(); $shape.Dispose(); $g.Dispose(); $bmp.Dispose(); $blue.Dispose(); $pen.Dispose()
}
$writer = [System.IO.BinaryWriter]::new([System.IO.File]::Create((Join-Path $PSScriptRoot '../Reader.ico')))
try {
    $writer.Write([UInt16]0); $writer.Write([UInt16]1); $writer.Write([UInt16]$images.Count)
    $pos = 6+16*$images.Count
    foreach($item in $images) {
        $writer.Write([byte]$item.size); $writer.Write([byte]$item.size); $writer.Write([UInt16]0)
        $writer.Write([UInt16]1); $writer.Write([UInt16]32)
        $writer.Write([int]$item.data.Length); $writer.Write([int]$pos)
        $pos += $item.data.Length
    }
    foreach($item in $images) { $writer.Write([byte[]]$item.data) }
} finally { $writer.Dispose() }
