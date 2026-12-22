#pragma once

#include <cstdint>
#include <filesystem>
#include <string>
#include <unordered_map>
#include <vector>

// Voices and pictures out of the player's own game files, so the mod ships none. Only reads; every size is checked
// against the file before it is used (any mod can ship an archive). This file does not use CommonLibSF.
namespace GameFiles
{
	// the voice files of one voice type ("npcfsarahmorgan"): a loose Data\Sound\Voice\Starfield.esm\<type>\<id>.wem
	// first, then the game's "Starfield - Voices*.ba2" (the patch before the others)
	class Voices
	{
	public:
		// read the archives' lists for one voice type (slow: a worker thread); how many files were found
		std::size_t Open(const std::filesystem::path& a_data, const std::string& a_type);
		bool        Read(std::uint32_t a_id, std::vector<char>& a_out) const;

	private:
		struct Entry
		{
			std::uint32_t archive = 0, packed = 0, size = 0;
			std::uint64_t offset = 0;
		};
		std::filesystem::path                    m_loose;
		std::vector<std::filesystem::path>       m_archives;
		std::unordered_map<std::uint32_t, Entry> m_files;
	};

	// a texture (BC1) of one of the game's texture archives as RGBA8, at most a_max pixels wide and high (a mip level);
	// a_name like "textures/a/b_color.dds"
	bool Texture(const std::filesystem::path& a_ba2, const std::string& a_name, int a_max, std::vector<std::uint8_t>& a_rgba, int& a_w, int& a_h);

	// the game's portrait of a companion (the memorial pictures): "sarahmorgan", "samcoe", "barrett", "andreja"
	bool Portrait(const std::string& a_who, int a_max, std::vector<std::uint8_t>& a_rgba, int& a_w, int& a_h);
}
