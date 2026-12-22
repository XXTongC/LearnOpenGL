#Requires -Version 5.1
[CmdletBinding()]
param(
    [Parameter(Mandatory)][string]$Reference,
    [Parameter(Mandatory)][string[]]$Candidate
)
$ErrorActionPreference = 'Stop'

# Limit parsing to the P6/RGB8 format written by RuntimeVerificationCapture.
# Use compiled loops for pixel differences instead of a per-byte PowerShell loop.
Add-Type -TypeDefinition @'
using System;
using System.IO;
using System.Text;
using System.Text.RegularExpressions;
public sealed class FrameImage
{
    public int Width, Height;
    public byte[] Rgb;
    public static FrameImage Read(string path)
    {
        using (var stream = File.OpenRead(path))
        {
            var header = new StringBuilder();
            int lines = 0;
            while (header.Length < 128 && lines < 3)
            {
                int next = stream.ReadByte();
                if (next < 0) break;
                header.Append((char)next);
                if (next == 10) ++lines;
            }
            var match = Regex.Match(header.ToString(), @"\AP6\r?\n([1-9][0-9]{0,4}) ([1-9][0-9]{0,4})\r?\n255\r?\n\z");
            if (!match.Success) throw new InvalidDataException("Invalid P6 header: " + path);
            int width = int.Parse(match.Groups[1].Value), height = int.Parse(match.Groups[2].Value);
            long length = (long)width * height * 3;
            if (length > 32 * 1024 * 1024 || stream.Length - stream.Position != length)
                throw new InvalidDataException("Unexpected RGB8 size: " + path);
            var rgb = new byte[(int)length];
            for (int read = 0; read < rgb.Length;)
            {
                int next = stream.Read(rgb, read, rgb.Length - read);
                if (next <= 0) throw new EndOfStreamException(path);
                read += next;
            }
            return new FrameImage { Width = width, Height = height, Rgb = rgb };
        }
    }
    public FrameDifference Compare(FrameImage other)
    {
        if (Width != other.Width || Height != other.Height)
            throw new InvalidDataException("Capture dimensions differ");
        var diff = new FrameDifference {
            MinX = Width, MinY = Height, MaxX = -1, MaxY = -1
        };
        long sum = 0;
        for (int pixel = 0; pixel < Width * Height; ++pixel)
        {
            int index = pixel * 3, maximum = 0;
            for (int channel = 0; channel < 3; ++channel)
            {
                int delta = Math.Abs((int)Rgb[index + channel] - other.Rgb[index + channel]);
                sum += delta;
                maximum = Math.Max(maximum, delta);
            }
            if (maximum == 0) continue;
            ++diff.ChangedPixels;
            diff.MaxChannelDifference = Math.Max(diff.MaxChannelDifference, maximum);
            int x = pixel % Width, y = pixel / Width;
            diff.MinX = Math.Min(diff.MinX, x); diff.MaxX = Math.Max(diff.MaxX, x);
            diff.MinY = Math.Min(diff.MinY, y); diff.MaxY = Math.Max(diff.MaxY, y);
        }
        diff.MeanAbsoluteDifference = (double)sum / Rgb.Length;
        return diff;
    }
}
public sealed class FrameDifference
{
    public int ChangedPixels, MaxChannelDifference, MinX, MinY, MaxX, MaxY;
    public double MeanAbsoluteDifference;
}
'@

$referencePath = (Resolve-Path -LiteralPath $Reference).Path
$referenceImage = [FrameImage]::Read($referencePath)
$referenceHash = (Get-FileHash -LiteralPath $referencePath).Hash
foreach ($path in $Candidate) {
    $candidatePath = (Resolve-Path -LiteralPath $path).Path
    $diff = $referenceImage.Compare([FrameImage]::Read($candidatePath))
    [pscustomobject]@{
        Reference = $referencePath; Candidate = $candidatePath
        ReferenceHash = $referenceHash; CandidateHash = (Get-FileHash -LiteralPath $candidatePath).Hash
        Width = $referenceImage.Width; Height = $referenceImage.Height
        ChangedPixels = $diff.ChangedPixels; MaxChannelDifference = $diff.MaxChannelDifference
        MeanAbsoluteDifference = $diff.MeanAbsoluteDifference
        Bounds = if ($diff.ChangedPixels) { "$($diff.MinX),$($diff.MinY)-$($diff.MaxX),$($diff.MaxY)" } else { $null }
    }
}
